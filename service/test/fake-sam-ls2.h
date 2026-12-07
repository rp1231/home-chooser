/* SPDX-License-Identifier: Apache-2.0 */
#pragma once
#include <luna-service2/lunaservice.h>

struct LSHandle {
	const char *name;
	LSMethod root[4];
	LSMethod internal[4];
};

struct LSMessage {
	const char *payload;
	const char *service;
	const char *app;
};
