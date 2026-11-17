// SPDX-License-Identifier: BSD-2-Clause-Patent
#import <Foundation/Foundation.h>
#import <dispatch/dispatch.h>
#include <dlfcn.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

static NSMutableDictionary *groupState;
static void prepareAccessoryGroup(unsigned attempt)
{
    typedef char *(*group_path_fn)(uint64_t, const char *, uint64_t *);
    group_path_fn pathForGroup = (group_path_fn)dlsym(RTLD_DEFAULT,
        "container_system_group_path_for_identifier");
    uint64_t error = 1;
    char *path = pathForGroup ? pathForGroup(0,
        "systemgroup.com.apple.accessorysetupkit", &error) : NULL;
    struct stat st;
    BOOL ready = path && !stat(path, &st) && S_ISDIR(st.st_mode);
    @synchronized (groupState) {
        groupState[@"attempt"] = @(attempt);
        groupState[@"ready"] = @(ready);
        groupState[@"native_error"] = @(error);
        groupState[@"api_available"] = @(pathForGroup != NULL);
        if (path) groupState[@"path"] = @(path);
        if (ready) { groupState[@"uid"] = @(st.st_uid); groupState[@"gid"] = @(st.st_gid); }
    }
    free(path);
    if (!ready && attempt < 3) {
        dispatch_after(dispatch_time(DISPATCH_TIME_NOW, 60 * NSEC_PER_SEC),
            dispatch_get_global_queue(QOS_CLASS_UTILITY, 0), ^{ prepareAccessoryGroup(attempt + 1); });
    }
}

void marble_start_accessory_container(void)
{
    groupState = [@{@"identifier": @"systemgroup.com.apple.accessorysetupkit",
                    @"ready": @NO, @"attempt": @0} mutableCopy];
    dispatch_after(dispatch_time(DISPATCH_TIME_NOW, 5 * NSEC_PER_SEC),
        dispatch_get_global_queue(QOS_CLASS_UTILITY, 0), ^{ prepareAccessoryGroup(1); });
}

int marble_copy_system_group_status(void **out, size_t *size)
{
    NSData *data;
    @synchronized (groupState) {
        data = [NSJSONSerialization dataWithJSONObject:groupState ?: @{} options:0 error:NULL];
    }
    if (!data) return 1;
    *out = malloc(data.length);
    if (!*out) return 1;
    *size = data.length;
    memcpy(*out, data.bytes, *size);
    return 0;
}
