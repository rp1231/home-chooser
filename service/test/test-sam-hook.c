/* SPDX-License-Identifier: Apache-2.0 */
#include <assert.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>
#include "fake-sam-ls2.h"
#include "json.h"

static void write_text(const char *path, const char *text)
{
	FILE *f = fopen(path, "w");
	assert(f && fputs(text, f) >= 0 && fclose(f) == 0);
}

static void create_dir(const char *path)
{
	assert(mkdir(path, 0700) == 0 || errno == EEXIST);
}

typedef struct {
	LSHandle *handle;
	LSMessage *message;
	const char *id;
	bool rewritten;
	unsigned calls;
} Launch;

static bool launch(LSHandle *handle, LSMessage *message, void *context)
{
	Launch *expected = context;
	assert(handle == expected->handle && message == expected->message);
	assert(LSMessageGetApplicationID(message) == message->app);
	const char *payload = LSMessageGetPayload(message);
	if ((payload != message->payload) != expected->rewritten)
		fprintf(stderr, "expected %s for %s; got %s\n", expected->rewritten ? expected->id : "original payload", message->payload, payload);
	assert((payload != message->payload) == expected->rewritten);
	LSMessage unrelated = {"{}", NULL, NULL};
	assert(LSMessageGetPayload(&unrelated) == unrelated.payload);
	++expected->calls;
	if (!expected->id) return false;
	jvalue_ref parsed = parse_object(payload);
	assert(parsed);
	char *id = get_string(parsed, "id");
	assert(id && strcmp(id, expected->id) == 0);
	jvalue_ref params = jobject_get(parsed, key_buf("params"));
	char *arg = get_string(params, "arg");
	assert(arg && strcmp(arg, "keep") == 0);
	g_free(id);
	g_free(arg);
	j_release(&parsed);
	return false;
}

static void expect_launch(LSHandle *handle, LSMethodFunction dispatch, const char *service,
	const char *app, const char *payload, const char *id, bool rewritten)
{
	LSMessage request = {payload, service, app};
	Launch expected = {handle, &request, id, rewritten, 0};
	assert(!dispatch(handle, &request, &expected));
	assert(expected.calls == 1);
	assert(LSMessageGetPayload(&request) == request.payload);
}

#define STOCK "com.webos.app.home"
#define DIRECT "{\"id\":\"" STOCK "\",\"params\":{\"arg\":\"keep\"}}"

int main(void)
{
	char work[] = "/tmp/homechooser-sam-hook-XXXXXX";
	assert(mkdtemp(work) && chdir(work) == 0);
	create_dir("state");
	create_dir("apps");
	create_dir("apps/org.example.home");
	write_text("state/home", "org.example.home");
	write_text("state/direct-launch", "org.example.home\n");
	write_text("apps/org.example.home/appinfo.json", "{\"id\":\"org.example.home\"}");
	LSHandle sam = {.name = "com.webos.applicationManager"};
	LSMethod methods[] = {{"launch", launch, LUNA_METHOD_FLAG_VALIDATE_IN}, {"launchDefaultApp", launch, 0}, {NULL, NULL, 0}};
	assert(LSRegisterCategory(&sam, "/", methods, NULL, NULL, NULL));
	assert(sam.root[0].flags == LUNA_METHOD_FLAG_VALIDATE_IN);
	LSMethodFunction direct = sam.root[0].function;
	expect_launch(&sam, direct, NULL, "org.example.player", DIRECT, "org.example.home", true);
	assert(LSRegisterCategory(&sam, NULL, methods, NULL, NULL, NULL));
	direct = sam.root[0].function;
	expect_launch(&sam, direct, "org.example.other.service", "org.example.other", DIRECT, "org.example.home", true);

	/* The same payload does not redirect through other methods, handles or categories. */
	expect_launch(&sam, sam.root[1].function, NULL, "org.example.player", DIRECT, STOCK, false);
	assert(LSRegisterCategory(&sam, "/internal", methods, NULL, NULL, NULL));
	expect_launch(&sam, sam.internal[0].function, NULL, "org.example.player", DIRECT, STOCK, false);
	LSHandle other = {.name = "com.webos.service.applicationManager"};
	assert(LSRegisterCategory(&other, "/", methods, NULL, NULL, NULL));
	expect_launch(&other, other.root[0].function, NULL, "org.example.player", DIRECT, STOCK, false);
	expect_launch(&sam, direct, NULL, "org.example.player", "{\"id\":\"org.example.unrelated\",\"params\":{\"arg\":\"keep\"}}",
		"org.example.unrelated", false);
	expect_launch(&sam, direct, NULL, "org.example.player", "{\"id\":\"" STOCK "\\u0000extra\"}", NULL, false);
	expect_launch(&sam, direct, NULL, "org.example.player", "{\"id\":\"" STOCK "\"", NULL, false);

	/* Preserve firmware preload and internal Luna requests, even when a launcher is ready. */
	expect_launch(&sam, direct, NULL, "org.example.player",
		"{\"id\":\"" STOCK "\",\"preload\":\"full\",\"preloadOnly\":true,\"params\":{\"arg\":\"keep\"}}", STOCK, false);
	expect_launch(&sam, direct, "com.webos.service.preloadmanager", NULL, DIRECT, STOCK, false);
	expect_launch(&sam, direct, "com.webos.applicationManager", NULL, DIRECT, STOCK, false);

	/* Changing the persisted choice immediately invalidates the old ready marker. */
	create_dir("apps/org.example.next");
	write_text("apps/org.example.next/appinfo.json", "{\"id\":\"org.example.next\"}");
	write_text("state/home", "org.example.next");
	expect_launch(&sam, direct, NULL, "org.example.player", DIRECT, STOCK, false);
	write_text("state/direct-launch", "org.example.next");
	expect_launch(&sam, direct, NULL, "org.example.player", DIRECT, "org.example.next", true);
	assert(unlink("apps/org.example.next/appinfo.json") == 0);
	expect_launch(&sam, direct, NULL, "org.example.player", DIRECT, STOCK, false);

	/* A missing or untrusted ready marker fails open without blocking dispatch. */
	write_text("state/home", "org.example.home");
	assert(unlink("state/direct-launch") == 0);
	expect_launch(&sam, direct, NULL, "org.example.player", DIRECT, STOCK, false);
	assert(symlink("home", "state/direct-launch") == 0);
	expect_launch(&sam, direct, NULL, "org.example.player", DIRECT, STOCK, false);
	assert(unlink("state/direct-launch") == 0 && mkfifo("state/direct-launch", 0600) == 0);
	expect_launch(&sam, direct, NULL, "org.example.player", DIRECT, STOCK, false);
	assert(unlink("state/direct-launch") == 0);
	write_text("state/direct-launch", "org.example.home");
	assert(chmod("state/direct-launch", 0666) == 0);
	expect_launch(&sam, direct, NULL, "org.example.player", DIRECT, STOCK, false);
	assert(unlink("state/direct-launch") == 0);

	/* An explicitly selected stock Home still launches stock, even if marked ready. */
	create_dir("apps/" STOCK);
	write_text("apps/" STOCK "/appinfo.json", "{\"id\":\"" STOCK "\"}");
	write_text("state/home", STOCK);
	write_text("state/direct-launch", STOCK);
	expect_launch(&sam, direct, NULL, "org.example.player", DIRECT, STOCK, false);

	assert(unlink("state/direct-launch") == 0 && unlink("state/home") == 0 && rmdir("state") == 0);
	assert(unlink("apps/org.example.home/appinfo.json") == 0 && rmdir("apps/org.example.home") == 0);
	assert(rmdir("apps/org.example.next") == 0);
	assert(unlink("apps/" STOCK "/appinfo.json") == 0 && rmdir("apps/" STOCK) == 0 && rmdir("apps") == 0);
	assert(chdir("/") == 0 && rmdir(work) == 0);
	return 0;
}
