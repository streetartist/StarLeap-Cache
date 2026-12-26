/*
 * Copyright(c) 2019-2022 Intel Corporation
 * Copyright(c) 2024 Huawei Technologies
 * Copyright(c) 2026 Unvertical
 * SPDX-License-Identifier: BSD-3-Clause
 */

#include <stdio.h>
#include <stdlib.h>
#include <errno.h>
#include <string.h>
#include <semaphore.h>
#include <ocf/ocf.h>
#include "data.h"
#include "ctx.h"
#include "queue_thread.h"

#ifdef STARLEAP_REOPEN_TEST
extern bool starleap_reopen;
extern bool starleap_simulate_source_missing;
static bool reattach_test;
#endif
#ifdef STARLEAP_WINSPD_LAB
#include "cache-capacity.h"
static uint32_t selected_line;
#endif
/*
 * Cache private data. Used to share information between async contexts.
 */
struct cache_priv {
	ocf_queue_t mngt_queue;
	ocf_queue_t io_queue;
};

/*
 * Queue ops providing interface for running queue thread in asynchronous
 * way. Optional synchronous kick callback is not provided. The stop()
 * operation is called just before queue is being destroyed.
 */
const struct ocf_queue_ops queue_ops = {
	.kick = queue_thread_kick,
	.stop = queue_thread_stop,
};

/*
 * Simple completion context. As lots of OCF API functions work asynchronously
 * and call completion callback when job is done, we need some structure to
 * share program state with completion callback. In this case we have a
 * variable pointer to propagate error code and a semaphore to signal
 * completion.
 *
 */
struct simple_context {
	int *error;
	sem_t sem;
};

/*
 * Basic asynchronous completion callback. Just propagate error code and
 * up the semaphore.
 */
static void simple_complete(ocf_cache_t cache, void *priv, int error)
{
	struct simple_context *context= priv;

	*context->error = error;
	sem_post(&context->sem);
}

/*
 * Function starting cache and attaching cache device.
 */
int initialize_cache(ocf_ctx_t ctx, ocf_cache_t *cache)
{
	struct ocf_mngt_cache_config cache_cfg = { .name = "cache1" };
	struct ocf_mngt_cache_attach_config attach_cfg = { };
	ocf_volume_t volume;
	ocf_volume_type_t type;
	struct ocf_volume_uuid uuid;
	struct cache_priv *cache_priv;
	struct simple_context context;
	int ret;

	/* Initialize completion semaphore */
	ret = sem_init(&context.sem, 0, 0);
	if (ret)
		return ret;

	/*
	 * Asynchronous callbacks will assign error code to ret. That
	 * way we have always the same variable holding last error code.
	 */
	context.error = &ret;

	/* Cache configuration */
	ocf_mngt_cache_config_set_default(&cache_cfg);
	#ifndef STARLEAP_REOPEN_TEST
    cache_cfg.metadata_volatile = true;
#endif
#ifdef STARLEAP_WINSPD_LAB
    if (!starleap_reopen) cache_cfg.cache_line_size = selected_line;
#endif
	cache_cfg.cache_mode = ocf_cache_mode_wi;

	/* Cache device (volume) configuration */
	type = ocf_ctx_get_volume_type(ctx, VOL_TYPE);
	ret = ocf_uuid_set_str(&uuid, "cache");
	if (ret)
		goto err_sem;

	ret = ocf_volume_create(&volume, type, &uuid);
	if (ret)
		goto err_sem;

	ocf_mngt_cache_attach_config_set_default(&attach_cfg);
	attach_cfg.device.volume = volume;

	/*
	 * Allocate cache private structure. We can not initialize it
	 * on stack, as it may be used in various async contexts
	 * throughout the entire live span of cache object.
	 */
	cache_priv = calloc(1, sizeof(*cache_priv));
	if (!cache_priv) {
		ret = -ENOMEM;
		goto err_vol;
	}

	/* Start cache */
	ret = ocf_mngt_cache_start(ctx, cache, &cache_cfg, NULL);
	if (ret)
		goto err_priv;

	/* Assing cache priv structure to cache. */
	ocf_cache_set_priv(*cache, cache_priv);

	/*
	 * Create management queue. It will be used for performing various
	 * asynchronous management operations, such as attaching cache volume
	 * or adding core object. This has to be done before any other
	 * management operation. Management queue is treated specially,
	 * and it may not be used for submitting IO requests. It also will not
	 * be put on the cache stop - we have to put it manually at the end.
	 */
	ret = ocf_queue_create_mngt(*cache, &cache_priv->mngt_queue,
			&queue_ops);
	if (ret)
		goto err_cache;

	/* Create queue which will be used for IO submission. */
	ret = ocf_queue_create(*cache, &cache_priv->io_queue, &queue_ops);
	if (ret)
		goto err_cache;

	ret = initialize_threads(cache_priv->mngt_queue, cache_priv->io_queue);
	if (ret)
		goto err_cache;

	/* Attach volume to cache */
	#ifdef STARLEAP_REOPEN_TEST
    attach_cfg.discard_on_start = false;
    attach_cfg.disable_cleaner = true;
    if (starleap_reopen) {
        attach_cfg.open_cores = !reattach_test;
        ocf_mngt_cache_load(*cache, &attach_cfg, simple_complete, &context);
    } else
#endif
        ocf_mngt_cache_attach(*cache, &attach_cfg, simple_complete, &context);
	sem_wait(&context.sem);
	if (ret)
		goto err_cache;

    ocf_volume_destroy(volume);
    sem_destroy(&context.sem);
    return 0;

err_cache:;
    int stop_error = 0;
    context.error = &stop_error;
    ocf_mngt_cache_stop(*cache, simple_complete, &context);
    sem_wait(&context.sem);
    if (cache_priv->mngt_queue)
        ocf_queue_put(cache_priv->mngt_queue);
err_priv:
	free(cache_priv);
err_vol:
	ocf_volume_destroy(volume);
err_sem:
	sem_destroy(&context.sem);
	return ret;
}

/*
 * Add core completion callback context. We need this to propagate error code
 * and handle to freshly initialized core object.
 */
struct add_core_context {
	ocf_core_t *core;
	int *error;
	sem_t sem;
};

/* Add core complete callback. Just rewrite args to context structure and
 * up the semaphore.
 */
static void add_core_complete(ocf_cache_t cache, ocf_core_t core,
		void *priv, int error)
{
	struct add_core_context *context = priv;

	*context->core = core;
	*context->error = error;
	sem_post(&context->sem);
}

/*
 * Function adding cache to core.
 */
int initialize_core(ocf_cache_t cache, ocf_core_t *core)
{
	struct ocf_mngt_core_config core_cfg = { };
	struct add_core_context context;
	int ret;

	/* Initialize completion semaphore */
	ret = sem_init(&context.sem, 0, 0);
	if (ret)
		return ret;

	/*
	 * Asynchronous callback will assign core handle to core,
	 * and to error code to ret.
	 */
	context.core = core;
	context.error = &ret;

	/* Core configuration */
	ocf_mngt_core_config_set_default(&core_cfg);
	strcpy(core_cfg.name, "core1");
	core_cfg.volume_type = VOL_TYPE;
#ifdef STARLEAP_REOPEN_TEST
    core_cfg.try_add = reattach_test;
#endif
	ret = ocf_uuid_set_str(&core_cfg.uuid, "core");
	if (ret)
		goto err_sem;

	/* Add core to cache */
	ocf_mngt_cache_add_core(cache, &core_cfg, add_core_complete, &context);
	sem_wait(&context.sem);

err_sem:
	sem_destroy(&context.sem);

	return ret;
}

/*
 * Callback function called when write completes.
 */
void complete_write(ocf_io_t io, void *priv1, void *priv2, int error)
{
	struct volume_data *data = ocf_io_get_data(io);

	printf("WRITE COMPLETE: (error: %d)\n", error);

	/* Free data buffer and io */
	ctx_data_free(data);
	ocf_io_put(io);
}

/*
 * Callback function called when read completes.
 */
void complete_read(ocf_io_t io, void *priv1, void *priv2, int error)
{
	struct volume_data *data = ocf_io_get_data(io);

	printf("READ COMPLETE (error: %d)\n", error);
	printf("DATA: \"%s\"\n", (char *)data->ptr);

	/* Free data buffer and io */
	ctx_data_free(data);
	ocf_io_put(io);
}

/*
 * Wrapper function for io submition.
 */
int starleap_submit_io(ocf_core_t core, struct volume_data *data,
		uint64_t addr, uint64_t len, int dir,
        uint32_t io_class, uint64_t flags, void *completion_context, ocf_end_io_t cmpl)
{
	ocf_cache_t cache = ocf_core_get_cache(core);
	ocf_volume_t core_vol = ocf_core_get_front_volume(core);
	struct cache_priv *cache_priv = ocf_cache_get_priv(cache);
	ocf_io_t io;

	/* Allocate new io */
	io = ocf_volume_new_io(core_vol, cache_priv->io_queue, addr, len, dir, io_class, flags);
	if (!io)
		return -ENOMEM;

	/* Assign data to io */
    int ret = ocf_io_set_data(io, data, 0);
    if (ret) {
        ocf_io_put(io);
        return ret;
    }
	/* Setup completion function */
	ocf_io_set_cmpl(io, completion_context, NULL, cmpl);
	/* Submit io */
	ocf_core_submit_io(io);

	return 0;
}

int submit_io(ocf_core_t core, struct volume_data *data,
        uint64_t addr, uint64_t len, int dir, ocf_end_io_t cmpl)
{
    return starleap_submit_io(core, data, addr, len, dir, 0, 0, NULL, cmpl);
}

/*
 * This function simulates actual business logic.
 *
 * It performs following steps:
 * 1. Allocate data buffer for write and write it with example data.
 * 2. Allocate new io, configure it for write, setup completion callback
 *    and perform write to the core.
 * 3. Wait for write io completion (write is handled synchronosly, so no
 *    actual wait is needed, but in real life we would need to use some
 *    synchronization to be sure, that completion function has been already
 *    called). Alternatively we could issue read io from write completion
 *    callback.
 * 4. Allocate data buffer for read.
 * 5. Allocate new io, configure it for read, setup completion callback
 *    and perform read from the core, from the same address where data
 *    was previously written.
 * 6. Print example data in read completion callback.
 *
 * Data buffers and ios are freed in completion callbacks, so there is no
 * need to handle freeing in this function.
 */
static sem_t io_done;
static int io_error;
static void checked_complete(ocf_io_t io, void *p1, void *p2, int error)
{
    io_error = error;
    ocf_io_put(io);
    sem_post(&io_done);
}
static void transfer(ocf_core_t core, struct volume_data *data, int dir)
{
    if (submit_io(core, data, 0, 4096, dir, checked_complete)) abort();
    while (sem_wait(&io_done) && errno == EINTR) {}
    if (io_error) abort();
}
void perform_workload(ocf_core_t core)
{
    struct volume_data *data = ctx_data_alloc(1);
    if (!data || sem_init(&io_done, 0, 0)) abort();
    for (unsigned pass = 0; pass < 32; ++pass) {
        memset(data->ptr, pass + 1, 4096);
        transfer(core, data, OCF_WRITE);
        for (unsigned repeat = 0; repeat < 3; ++repeat) {
            memset(data->ptr, 0, 4096);
            transfer(core, data, OCF_READ);
            for (unsigned i = 0; i < 4096; ++i)
                if (((unsigned char *)data->ptr)[i] != pass + 1) abort();
        }
    }
    ctx_data_free(data);
    sem_destroy(&io_done);
    struct ocf_stats_requests stats;
    if (ocf_stats_collect_core(core, NULL, &stats, NULL, NULL)) abort();
    if (stats.rd_hits.value == 0) abort();
    printf("Verified cache read hits: %" PRIu64 "\n", stats.rd_hits.value);
    puts("PASS: OCF WI overwrite/read verification (32 generations, 96 reads)");
}

#ifdef STARLEAP_REOPEN_TEST
static int reattach_source(ocf_cache_t cache, ocf_core_t *core)
{
    if (!ocf_cache_is_incomplete(cache))
        return -EINVAL;
    starleap_simulate_source_missing = true;
    int error = initialize_core(cache, core);
    starleap_simulate_source_missing = false;
    if (!error || !ocf_cache_is_incomplete(cache))
        return -EINVAL;
    puts("PASS: source unavailable; cache remains inactive.");
    error = initialize_core(cache, core);
    if (!error && ocf_cache_is_incomplete(cache))
        return -EIO;
    if (!error)
        puts("PASS: same source resumed after simulated reconnect.");
    return error;
}

static int reopen_verify(ocf_core_t core) {
    if (!starleap_reopen) {
        perform_workload(core);
        puts("PASS: fixture populated.");
        return 0;
    }
    struct volume_data *data = ctx_data_alloc(1);
    if (!data || sem_init(&io_done, 0, 0))
        abort();
    struct ocf_stats_requests counters;
    if (ocf_stats_collect_core(core, NULL, &counters, NULL, NULL))
        abort();
    uint64_t before = counters.rd_hits.value;
    memset(data->ptr, 0, 4096);
    transfer(core, data, OCF_READ);
    for (unsigned i = 0; i < 4096; ++i)
        if (((unsigned char *)data->ptr)[i] != 32)
            abort();
    ctx_data_free(data);
    sem_destroy(&io_done);
    if (ocf_stats_collect_core(core, NULL, &counters, NULL, NULL) ||
        counters.rd_hits.value != before + 1)
        return -EIO;
    puts("PASS: first read after process restart hit the retained cache.");
    return 0;
}
#endif

static void remove_core_complete(void *priv, int error)
{
	struct simple_context *context = priv;

	*context->error = error;
	sem_post(&context->sem);
}

#ifdef STARLEAP_WINSPD_LAB
int starleap_serve(ocf_core_t core, uint64_t ram_mib, HANDLE owner);
int starleap_stop(DWORD pid);
#include "persistent-pair.h"
#include "cache-policy.h"
static bool pair_started;
#endif
int main(int argc, char *argv[])
{
	struct cache_priv *cache_priv;
	struct simple_context context;
	ocf_ctx_t ctx;
	ocf_cache_t cache1;
	ocf_core_t core1;
	int ret;

	/* Initialize completion semaphore */
	ret = sem_init(&context.sem, 0, 0);
	if (ret) {
		printf("Error: Unable to initialize completion semaphore\n");
		goto sem_err;
	}
	context.error = &ret;

	#ifdef STARLEAP_WINSPD_LAB
    setvbuf(stdout, NULL, _IOLBF, 0);
    if (argc == 2 && strcmp(argv[1], "--describe") == 0) {
        sem_destroy(&context.sem);
        return starleap_pair_describe();
    }
    if (argc == 2 && strcmp(argv[1], "--probe-source") == 0) {
        sem_destroy(&context.sem);
        return starleap_pair_probe();
    }
    if ((argc == 2 || argc == 3) && strcmp(argv[1], "--stop") == 0) {
        sem_destroy(&context.sem);
        if (argc == 3 && (!*argv[2] || strspn(argv[2], "0123456789") != strlen(argv[2]) || !strtoul(argv[2], NULL, 10))) return EINVAL;
        return starleap_stop(argc == 3 ? strtoul(argv[2], NULL, 10) : 0);
    }
#endif
    #ifdef STARLEAP_WINSPD_LAB
    struct starleap_policy policy = {0};
    if (argc < 2 ||
        (strcmp(argv[1], "--create") && strcmp(argv[1], "--reattach-confirmed") && strcmp(argv[1], "--reattach-cold")) ||
        starleap_policy_parse(&policy, argc - 2, argv + 2)) {
        fputs("Use --create, --reattach-confirmed, or --reattach-cold with valid cache options.\n", stderr);
        sem_destroy(&context.sem);
        return EINVAL;
    }
    enum pair_mode mode = !strcmp(argv[1], "--create") ? PAIR_CREATE :
        !strcmp(argv[1], "--reattach-cold") ? PAIR_COLD : PAIR_REUSE;
    starleap_reopen = mode == PAIR_REUSE;
    reattach_test = starleap_reopen;
    if (starleap_reopen && !policy.override_policy && (policy.nhit || policy.readahead)) {
        sem_destroy(&context.sem);
        return EINVAL;
    }
    HANDLE owner = policy.owner_pid ? OpenProcess(SYNCHRONIZE, FALSE, policy.owner_pid) : NULL;
    if (policy.owner_pid && !owner) { sem_destroy(&context.sem); return EXIT_FAILURE; }
    uint64_t budget = sl_available_memory();
    if (policy.ram_mib > sl_ram_mib(budget)) {
        fputs("CAPACITY-RAM\n", stderr);
        sem_destroy(&context.sem);
        return EXIT_FAILURE;
    }
    uint64_t configured_bytes = policy.cache_mib_set ? policy.cache_mib * SL_MIB :
        (mode == PAIR_CREATE ? 200 * SL_MIB : starleap_pair_saved_bytes());
    selected_line = sl_cache_line(configured_bytes, sl_after_ram(budget, policy.ram_mib));
    if (!selected_line && configured_bytes) {
        fputs("CAPACITY-INDEX\n", stderr);
        sem_destroy(&context.sem);
        return EXIT_FAILURE;
    }
#ifdef STARLEAP_PRODUCT
    HANDLE singleton = CreateMutexW(NULL, FALSE, L"Global\\StarLeap.Cache.Engine.v1");
    if (!singleton || GetLastError() == ERROR_ALREADY_EXISTS) {
        if (singleton) CloseHandle(singleton);
        fputs("ENGINE-BUSY\n", stderr);
        sem_destroy(&context.sem);
        return EXIT_FAILURE;
    }
    /* Keep the handle until process exit, including the final state commit. */
#endif
    ret = starleap_pair_start(mode, policy.source_disk,
        policy.cache_mib_set ? policy.cache_mib : PAIR_SAVED_CAPACITY, policy.source_write, policy.expected_source, policy.source_volume);
    if (ret) {
        sem_destroy(&context.sem);
        return EXIT_FAILURE;
    }
    pair_started = true;
    if (!starleap_pair_bytes(false)) {
        ret = starleap_serve(NULL, policy.ram_mib, owner);
        sem_destroy(&context.sem);
        return starleap_pair_finish(ret == 0) || ret ? EXIT_FAILURE : EXIT_SUCCESS;
    }
    #elif defined(STARLEAP_REOPEN_TEST)
    if (argc != 2 || (strcmp(argv[1], "--create") && strcmp(argv[1], "--reload") &&
                      strcmp(argv[1], "--reattach"))) {
        sem_destroy(&context.sem);
        return EINVAL;
    }
    starleap_reopen = strcmp(argv[1], "--create") != 0;
    reattach_test = strcmp(argv[1], "--reattach") == 0;
    #endif
    int workload_error = 0;
    /* Initialize OCF context */
	if ((ret = ctx_init(&ctx))) {
		printf("Error: Unable to initialize context\n");
		goto ctx_err;
	}

	/* Start cache */
	if ((ret = initialize_cache(ctx, &cache1))) {
		printf("Error: Unable to start cache\n");
		goto cache_err;
	}

	/* Add core */
	#ifdef STARLEAP_REOPEN_TEST
    if (reattach_test)
#ifdef STARLEAP_WINSPD_LAB
        ret = initialize_core(cache1, &core1);
#else
        ret = reattach_source(cache1, &core1);
#endif
    else if (starleap_reopen)
        ret = ocf_core_get_by_name(cache1, "core1", sizeof("core1") - 1, &core1);
    else
#endif
        ret = initialize_core(cache1, &core1);
    if (ret) {
		printf("Error: Unable to add core\n");
		workload_error = ret;
		goto stop_cache;
	}

	/* Do some actual io operations */
#ifdef STARLEAP_WINSPD_LAB
    if (!starleap_reopen || policy.override_policy) {
        workload_error = starleap_policy_apply(cache1, &policy);
        if (!workload_error && (policy.nhit || policy.readahead || policy.override_policy)) {
            ocf_mngt_cache_save(cache1, simple_complete, &context);
            sem_wait(&context.sem);
            workload_error = ret;
        }
    }
    if (!workload_error)
        workload_error = starleap_policy_report(cache1);
    if (!workload_error)
        workload_error = starleap_serve(core1, policy.ram_mib, owner);
    else
        fprintf(stderr, "Failed to configure or load the OCF policy: %d\n", workload_error);
#elif defined(STARLEAP_REOPEN_TEST)
    workload_error = reopen_verify(core1);
#else
    perform_workload(core1);
#endif

	#ifndef STARLEAP_REOPEN_TEST
    /* Remove core from cache */
	ocf_mngt_cache_remove_core(core1, remove_core_complete, &context);
	sem_wait(&context.sem);
	if (ret) {
		printf("Error: Unable to remove core\n");
		workload_error = ret;
		goto stop_cache;
	}

	#endif
stop_cache:
	cache_priv = ocf_cache_get_priv(cache1);
	ocf_mngt_cache_stop(cache1, simple_complete, &context);
	sem_wait(&context.sem);
	if (ret) {
		printf("Error: Unable to stop cache\n");
	}



	/* Put the management queue */
	ocf_queue_put(cache_priv->mngt_queue);

	free(cache_priv);
	if (!ret) ret = workload_error;
cache_err:
	/* Deinitialize context */
	ctx_cleanup(ctx);
ctx_err:
	/* Destroy completion semaphore */
	sem_destroy(&context.sem);
sem_err:
#ifdef STARLEAP_WINSPD_LAB
    if (pair_started && starleap_pair_finish(ret == 0) && !ret)
        ret = -EIO;
    if (!ret)
        puts("PASS: orderly WinSpd and OCF shutdown.");
#endif
    return ret;
}
