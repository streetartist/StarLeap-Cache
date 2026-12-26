/*
 * Copyright(c) 2019-2021 Intel Corporation
 * SPDX-License-Identifier: BSD-3-Clause
 */

#ifndef __DATA_H__
#define __DATA_H__

struct volume_data {
	void *ptr;
	int offset;
#ifdef STARLEAP_WINSPD_LAB
	int read_from_source;
#endif
};

#endif
