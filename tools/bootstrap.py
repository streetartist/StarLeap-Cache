"""Prepare the pinned upstream example and a MinGW Windows environment port.
Generated sources retain upstream copyright headers. No disks are accessed.
"""
from pathlib import Path
import shutil

root = Path(__file__).resolve().parents[1]
up = root / 'vendor/ocf'
env = root / 'engine/ocf-port'
example = root / 'tests/ocf-smoke'
env.mkdir(parents=True, exist_ok=True)
example.mkdir(parents=True, exist_ok=True)
for p in (up / 'env/posix').iterdir():
    if p.suffix in ('.c', '.h'):
        shutil.copyfile(p, env / p.name)
for p in (up / 'example/simple/src').iterdir():
    shutil.copyfile(p, example / p.name)
p = env / 'ocf_env_default.h'
s = p.read_text()
for h in ['linux/limits.h', 'linux/stddef.h', 'sys/param.h', 'sys/mman.h', 'zlib.h']:
    s = s.replace(f'#include <{h}>', '')
s = s.replace('#include <stdlib.h>', '#define WIN32_LEAN_AND_MEAN\n#define NOMINMAX\n#include <windows.h>\n#include <stdlib.h>\n#ifndef MIN\n#define MIN(a,b) ((a)<(b)?(a):(b))\n#endif')
s = s.replace('#define ENV_PRIu64 "lu"', '#define ENV_PRIu64 PRIu64').replace('#define ENV_PRId64 "ld"', '#define ENV_PRId64 PRId64')
# Windows uses LLP64: long is 32 bits, including in a 64-bit executable.
a, b = s.index('typedef struct {\n\tvolatile long counter;'), s.index('/* SPINLOCK */')
s = s[:a] + s[a:b].replace('long', 'int64_t') + s[b:]
s = s.replace('CLOCK_REALTIME', 'CLOCK_MONOTONIC')
s = s.replace('return (uint64_t)(-1);', '''MEMORYSTATUSEX m = { .dwLength = sizeof m };
    if (!GlobalMemoryStatusEx(&m)) return 0;
    return MIN(m.ullAvailPhys, MIN(m.ullAvailPageFile, m.ullAvailVirtual));''')
s = s.replace('typedef uint8_t u8;', 'typedef unsigned int uint;\ntypedef uint8_t u8;')
p.write_text(s)
p = env / 'ocf_env.c'
s = p.read_text().replace('#include <execinfo.h>', '')
a, b = s.index('void env_stack_trace(void)'), s.index('/* CRC */')
s = s[:a] + 'void env_stack_trace(void) { fprintf(stderr, "OCF invariant failed\\n"); }\n\n' + s[b:]
s = s.replace('return crc32(crc, data, len);', '''crc = ~crc;
    while (len--) {
        crc ^= *data++;
        for (unsigned bit = 0; bit < 8; ++bit)
            crc = (crc >> 1) ^ (0xedb88320u & (0u - (crc & 1u)));
    }
    return ~crc;''')
s = s.replace('cpu = sched_getcpu();', 'cpu = 0; /* Single serialized execution context for initial correctness port. */')
s = s.replace('int num = sysconf(_SC_NPROCESSORS_ONLN);', 'int num = 1;')
p.write_text(s)
# Wait for each request; the upstream demonstration otherwise assumes synchronous IO.
p = example / 'main.c'
s = p.read_text().replace('cache_cfg.metadata_volatile = true;', 'cache_cfg.metadata_volatile = true;\n\tcache_cfg.cache_mode = ocf_cache_mode_wi;')
a, b = s.index('void perform_workload('), s.index('static void remove_core_complete')
s = s[:a] + '''static sem_t io_done;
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
    printf("Verified cache read hits: %" PRIu64 "\\n", stats.rd_hits.value);
    puts("PASS: OCF WI overwrite/read verification (32 generations, 96 reads)");
}

''' + s[b:]
s = s.replace('if (ctx_init(&ctx))', 'if ((ret = ctx_init(&ctx)))')
s = s.replace('if (initialize_cache(ctx, &cache1))', 'if ((ret = initialize_cache(ctx, &cache1)))')
s = s.replace('if (initialize_core(cache1, &core1))', 'if ((ret = initialize_core(cache1, &core1)))')
s = s.replace('cache_priv = malloc(sizeof(*cache_priv));', 'cache_priv = calloc(1, sizeof(*cache_priv));')
begin = s.index('\tif (ret) {\n\t\tocf_mngt_cache_stop(*cache, simple_complete, &context);')
end = s.index('\n\n\t/* Create queue', begin)
s = s[:begin] + '\tif (ret)\n\t\tgoto err_cache;' + s[end:]
s = s.replace('''\tocf_volume_destroy(volume);

\treturn 0;

err_cache:
\tocf_mngt_cache_stop(*cache, simple_complete, &context);
\tocf_queue_put(cache_priv->mngt_queue);''', '''    ocf_volume_destroy(volume);
    sem_destroy(&context.sem);
    return 0;

err_cache:;
    int stop_error = 0;
    context.error = &stop_error;
    ocf_mngt_cache_stop(*cache, simple_complete, &context);
    sem_wait(&context.sem);
    if (cache_priv->mngt_queue)
        ocf_queue_put(cache_priv->mngt_queue);''', 1)
s = s.replace('/*\n * Cache private data.', '''#ifdef STARLEAP_REOPEN_TEST
extern bool starleap_reopen;
extern bool starleap_simulate_source_missing;
static bool reattach_test;
#endif
#ifdef STARLEAP_WINSPD_LAB
#include "cache-capacity.h"
static uint32_t selected_line;
#endif
/*
 * Cache private data.''')
s = s.replace('cache_cfg.metadata_volatile = true;', '''#ifndef STARLEAP_REOPEN_TEST
    cache_cfg.metadata_volatile = true;
#endif
#ifdef STARLEAP_WINSPD_LAB
    if (!starleap_reopen) cache_cfg.cache_line_size = selected_line;
#endif''')
s = s.replace('ocf_mngt_cache_attach(*cache, &attach_cfg, simple_complete, &context);', '''#ifdef STARLEAP_REOPEN_TEST
    attach_cfg.discard_on_start = false;
    attach_cfg.disable_cleaner = true;
    if (starleap_reopen) {
        attach_cfg.open_cores = !reattach_test;
        ocf_mngt_cache_load(*cache, &attach_cfg, simple_complete, &context);
    } else
#endif
        ocf_mngt_cache_attach(*cache, &attach_cfg, simple_complete, &context);''')
s = s.replace('static void remove_core_complete', '''#ifdef STARLEAP_REOPEN_TEST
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

static void remove_core_complete''')
s = s.replace('int main(int argc, char *argv[])', '''#ifdef STARLEAP_WINSPD_LAB
int starleap_serve(ocf_core_t core, uint64_t ram_mib, HANDLE owner);
int starleap_stop(DWORD pid);
#include "persistent-pair.h"
#include "cache-policy.h"
static bool pair_started;
#endif
int main(int argc, char *argv[])''')
s = s.replace('/* Initialize OCF context */', '''#ifdef STARLEAP_WINSPD_LAB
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
        fputs("Use --create, --reattach-confirmed, or --reattach-cold with valid cache options.\\n", stderr);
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
        fputs("CAPACITY-RAM\\n", stderr);
        sem_destroy(&context.sem);
        return EXIT_FAILURE;
    }
    uint64_t configured_bytes = policy.cache_mib_set ? policy.cache_mib * SL_MIB :
        (mode == PAIR_CREATE ? 200 * SL_MIB : starleap_pair_saved_bytes());
    selected_line = sl_cache_line(configured_bytes, sl_after_ram(budget, policy.ram_mib));
    if (!selected_line && configured_bytes) {
        fputs("CAPACITY-INDEX\\n", stderr);
        sem_destroy(&context.sem);
        return EXIT_FAILURE;
    }
#ifdef STARLEAP_PRODUCT
    HANDLE singleton = CreateMutexW(NULL, FALSE, L"Global\\\\StarLeap.Cache.Engine.v1");
    if (!singleton || GetLastError() == ERROR_ALREADY_EXISTS) {
        if (singleton) CloseHandle(singleton);
        fputs("ENGINE-BUSY\\n", stderr);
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
    /* Initialize OCF context */''')
s = s.replace('core_cfg.volume_type = VOL_TYPE;', '''core_cfg.volume_type = VOL_TYPE;
#ifdef STARLEAP_REOPEN_TEST
    core_cfg.try_add = reattach_test;
#endif''')
s = s.replace('if ((ret = initialize_core(cache1, &core1)))', '''#ifdef STARLEAP_REOPEN_TEST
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
    if (ret)''')
s = s.replace('\tperform_workload(core1);', '''#ifdef STARLEAP_WINSPD_LAB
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
        fprintf(stderr, "Failed to configure or load the OCF policy: %d\\n", workload_error);
#elif defined(STARLEAP_REOPEN_TEST)
    workload_error = reopen_verify(core1);
#else
    perform_workload(core1);
#endif''')
s = s.replace('/* Remove core from cache */', '''#ifndef STARLEAP_REOPEN_TEST
    /* Remove core from cache */''').replace('/* Stop cache */\n\tocf_mngt_cache_stop',
        '#endif\n\t/* Stop cache */\n\tocf_mngt_cache_stop')
s = s.replace('\tfree(cache_priv);\ncache_err:',
              '\tfree(cache_priv);\n\tif (!ret) ret = workload_error;\ncache_err:')
# Keep the queue owner before stopping OCF, which releases the cache object.
# A failed core attach must also stop a cache that was already started.
s = s.replace('\t\tgoto core_err;', '\t\tworkload_error = ret;\n\t\tgoto stop_cache;')
s = s.replace('\t/* Stop cache */\n\tocf_mngt_cache_stop',
              'stop_cache:\n\tcache_priv = ocf_cache_get_priv(cache1);\n\tocf_mngt_cache_stop')
s = s.replace('core_err:\n\tcache_priv = ocf_cache_get_priv(cache1);', '')
s = s.replace('\tocf_io_set_data(io, data, 0);', '''    int ret = ocf_io_set_data(io, data, 0);
    if (ret) {
        ocf_io_put(io);
        return ret;
    }''')
begin = s.index('int submit_io(ocf_core_t core, struct volume_data *data,')
end = s.index('\n/*', begin)
submit = s[begin:end].replace('int submit_io(', 'int starleap_submit_io(')
submit = submit.replace('int dir, ocf_end_io_t cmpl)', 'int dir,\n        uint32_t io_class, uint64_t flags, void *completion_context, ocf_end_io_t cmpl)')
assert submit.count('len, dir, 0, 0)') == 1
submit = submit.replace('len, dir, 0, 0)', 'len, dir, io_class, flags)')
submit = submit.replace('ocf_io_set_cmpl(io, NULL, NULL, cmpl);', 'ocf_io_set_cmpl(io, completion_context, NULL, cmpl);')
s = s[:begin] + submit + '''
int submit_io(ocf_core_t core, struct volume_data *data,
        uint64_t addr, uint64_t len, int dir, ocf_end_io_t cmpl)
{
    return starleap_submit_io(core, data, addr, len, dir, 0, 0, NULL, cmpl);
}
''' + s[end:]
s = s.replace('sem_err:\n\treturn ret;', '''sem_err:
#ifdef STARLEAP_WINSPD_LAB
    if (pair_started && starleap_pair_finish(ret == 0) && !ret)
        ret = -EIO;
    if (!ret)
        puts("PASS: orderly WinSpd and OCF shutdown.");
#endif
    return ret;''')
p.write_text(s)
print('Prepared Windows port and checked OCF smoke workload')

# Trace whether WinSpd reads had to reach the source, independent of when
# OCF publishes its aggregate request counters.
p = example / 'data.h'
s = p.read_text()
needle = '\tint offset;'
assert s.count(needle) == 1
p.write_text(s.replace(needle, needle + '\n#ifdef STARLEAP_WINSPD_LAB\n\tint read_from_source;\n#endif'))

# A failed try_add must leave the already-existing inactive core intact.
# Keep the pinned checkout pristine and build this narrow override instead.
override = root / 'engine/ocf-overrides'
override.mkdir(exist_ok=True)
p = up / 'src/mngt/ocf_mngt_core.c'
s = p.read_text()
start = s.index('static void ocf_mngt_cache_try_add_core_insert(')
end = s.index('static void ocf_mngt_cache_add_core_prepare(', start)
insert = s[start:end]
needle = '\tcore->opened = true;'
assert insert.count(needle) == 1
insert = insert.replace(needle, '''    if (!core->front_volume.opened) {
        result = ocf_mngt_core_init_front_volume(core);
        if (result)
            goto error_after_open;
    }

\tcore->opened = true;''')
s = s[:start] + insert + s[end:]
needle = '\t\t_ocf_mngt_cache_add_core_handle_error(context);'
assert s.count(needle) == 1
s = s.replace(needle, '''        /* try_add opens an existing inactive core and unwinds in insert. */
        if (!context->cfg.try_add)
            _ocf_mngt_cache_add_core_handle_error(context);''')
needle = ('\t\tOCF_PL_STEP(ocf_mngt_cache_try_add_core_insert),\n'
          '\t\tOCF_PL_STEP(ocf_mngt_cache_add_core_init_front_volume),')
assert s.count(needle) == 1
s = s.replace(needle, '\t\tOCF_PL_STEP(ocf_mngt_cache_try_add_core_insert),')
(override / p.name).write_text(s)

p = up / 'src/engine/engine_common.c'
s = p.read_text()
needle = 'promote = ocf_promotion_req_should_promote(\n\t\t\tcache->promotion_policy, req);'
assert s.count(needle) == 1
s = s.replace(needle, '''promote = (req->rw == OCF_READ && (req->flags & STARLEAP_IO_APP_WARM)) ||
        ocf_promotion_req_should_promote(cache->promotion_policy, req);''')
(override / p.name).write_text('#include "app-io-flag.h"\n' + s)

# A read hit may try to move an existing line between classes. In the lab's
# single I/O queue, honor the new class limit before moving occupancy.
p = up / 'src/utils/utils_user_part.c'
s = p.read_text()
needle = '\t\tif (metadata_test_dirty(cache, line)) {'
start = s.index(needle, s.index('void ocf_user_part_move('))
s = s[:start] + '''        if ((req->flags & STARLEAP_IO_APP_CLASS) &&
                ocf_part_get_occupancy(&cache->user_parts[id_new].part) >=
                ocf_user_part_get_max_size(cache, &cache->user_parts[id_new]))
            continue;

''' + s[start:]
(override / p.name).write_text('#include "app-io-flag.h"\n' + s)

p = example / 'ctx.c'
s = p.read_text().replace('#include <execinfo.h>', '')
a, b = s.index('static int ctx_logger_dump_stack('), s.index('/*\n * This structure describes context config')
s = s[:a] + 'static int ctx_logger_dump_stack(ocf_logger_t logger) { env_stack_trace(); return 0; }\n\n' + s[b:]
s = s.replace('data->ptr = malloc(pages * PAGE_SIZE);', 'if (!data) return NULL;\n\tdata->ptr = malloc(pages * PAGE_SIZE);\n\tif (!data->ptr) { free(data); return NULL; }')
p.write_text(s)
