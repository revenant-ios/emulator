// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.
//

#import <Foundation/Foundation.h>
#include <dlfcn.h>
#include <fcntl.h>
#include <stdio.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>

#define FOLDER @"/private/var/revenant/install"
#define REQUESTS @"/private/var/revenant/install/requests"
#define MOBILE_INSTALLATION "/System/Library/PrivateFrameworks/MobileInstallation.framework/MobileInstallation"
#define DPKG "/usr/bin/dpkg"
#define INSTALL_TIMEOUT_SECONDS 900

typedef void (*InstallCallback)(void *user, CFDictionaryRef info);
typedef int (*InstallFunction)(NSString *path, NSDictionary *options, InstallCallback callback, void *user);

static void report(NSString *text)
{
    NSData *data = [text dataUsingEncoding:NSUTF8StringEncoding];
    int fd = open("/dev/console", O_WRONLY);
    if (fd >= 0) {
        write(fd, [data bytes], [data length]);
        close(fd);
    }
    write(1, [data bytes], [data length]);
}

static void installation_progress(void *user, CFDictionaryRef info)
{
    NSMutableDictionary *state = (NSMutableDictionary *)user;
    NSDictionary *update = (NSDictionary *)info;
    id value = [update objectForKey:@"Status"];
    if (value)
        [state setObject:[value description] forKey:@"installation"];
    value = [update objectForKey:@"Error"];
    if (value)
        [state setObject:[value description] forKey:@"error"];
    value = [update objectForKey:@"ErrorDetail"];
    if (value)
        [state setObject:[value description] forKey:@"detail"];
    NSString *installation = [state objectForKey:@"installation"];
    if ([installation isEqualToString:@"Complete"] || [state objectForKey:@"error"])
        [state setObject:[NSNumber numberWithBool:YES] forKey:@"finished"];
}

static int install_application(NSString *path, NSString *packageType, NSMutableDictionary *state)
{
    void *framework = dlopen(MOBILE_INSTALLATION, RTLD_LAZY);
    if (!framework) {
        [state setObject:[NSString stringWithFormat:@"cannot load MobileInstallation: %s", dlerror()] forKey:@"error"];
        return -1;
    }
    InstallFunction install = (InstallFunction)dlsym(framework, "MobileInstallationInstall");
    if (!install) {
        [state setObject:[NSString stringWithFormat:@"MobileInstallation has no MobileInstallationInstall: %s", dlerror()] forKey:@"error"];
        return -1;
    }
    NSMutableDictionary *options = [NSMutableDictionary dictionary];
    if (packageType)
        [options setObject:packageType forKey:@"PackageType"];
    int returned = install(path, options, installation_progress, state);
    [state setObject:[NSNumber numberWithInt:returned] forKey:@"returned"];
    char line[128];
    snprintf(line, sizeof line, "INSTALLER MobileInstallationInstall returned %d\n", returned);
    report([NSString stringWithUTF8String:line]);
    if (returned != 0) {
        [state setObject:[NSString stringWithFormat:@"MobileInstallationInstall returned %d", returned] forKey:@"error"];
        return returned;
    }
    NSDate *deadline = [NSDate dateWithTimeIntervalSinceNow:INSTALL_TIMEOUT_SECONDS];
    while (![state objectForKey:@"finished"] && [deadline timeIntervalSinceNow] > 0)
        [[NSRunLoop currentRunLoop] runMode:NSDefaultRunLoopMode beforeDate:[NSDate dateWithTimeIntervalSinceNow:0.5]];
    if (![state objectForKey:@"finished"] && ![state objectForKey:@"error"])
        [state setObject:[NSString stringWithFormat:@"the installation did not finish within %d seconds", INSTALL_TIMEOUT_SECONDS] forKey:@"error"];
    return returned;
}

static int run_dpkg(NSString *path, NSString *log, NSMutableDictionary *state)
{
    if (access(DPKG, X_OK) != 0) {
        [state setObject:@"this system has no dpkg" forKey:@"error"];
        return -1;
    }
    pid_t child = fork();
    if (child == 0) {
        int fd = open([log fileSystemRepresentation], O_WRONLY | O_CREAT | O_TRUNC, 0644);
        if (fd >= 0) {
            dup2(fd, 1);
            dup2(fd, 2);
            close(fd);
        }
        execl(DPKG, "dpkg", "-i", [path fileSystemRepresentation], (char *)NULL);
        _exit(127);
    }
    int status = 0;
    if (child < 0 || waitpid(child, &status, 0) < 0) {
        [state setObject:@"cannot run dpkg" forKey:@"error"];
        return -1;
    }
    int returned = WIFEXITED(status) ? WEXITSTATUS(status) : -1;
    [state setObject:[NSNumber numberWithInt:returned] forKey:@"returned"];
    if (returned != 0)
        [state setObject:[NSString stringWithFormat:@"dpkg exited with status %d; its output is in %@", returned, log] forKey:@"error"];
    return returned;
}

static NSString *field(NSString *key, NSString *value)
{
    NSArray *lines = [(value ? value : @"") componentsSeparatedByCharactersInSet:[NSCharacterSet newlineCharacterSet]];
    return [NSString stringWithFormat:@"%@=%@\n", key, [lines componentsJoinedByString:@" "]];
}

static void write_result(NSString *result, NSMutableDictionary *state)
{
    NSString *error = [state objectForKey:@"error"];
    NSNumber *returned = [state objectForKey:@"returned"];
    BOOL failed = error != nil || (returned != nil && [returned intValue] != 0);
    NSString *text = [NSString stringWithFormat:@"%@%@%@%@%@",
                      field(@"status", failed ? @"failed" : @"installed"),
                      field(@"returned", returned ? [returned description] : @"0"),
                      field(@"installation", [state objectForKey:@"installation"]),
                      field(@"error", error),
                      field(@"detail", [state objectForKey:@"detail"])];
    NSString *temporary = [result stringByAppendingString:@".tmp"];
    if (![text writeToFile:temporary atomically:NO encoding:NSUTF8StringEncoding error:NULL]) {
        report([NSString stringWithFormat:@"INSTALLER cannot write %@\n", result]);
        return;
    }
    [[NSFileManager defaultManager] moveItemAtPath:temporary toPath:result error:NULL];
}

static NSDictionary *parse_request(NSString *text)
{
    NSMutableDictionary *request = [NSMutableDictionary dictionary];
    for (NSString *line in [text componentsSeparatedByCharactersInSet:[NSCharacterSet newlineCharacterSet]]) {
        NSRange separator = [line rangeOfString:@"="];
        if (separator.location == NSNotFound)
            continue;
        [request setObject:[line substringFromIndex:separator.location + 1]
                    forKey:[line substringToIndex:separator.location]];
    }
    return request;
}

static void handle(NSString *name)
{
    NSString *base = [name substringToIndex:[name length] - [@".request" length]];
    NSString *request_path = [REQUESTS stringByAppendingPathComponent:name];
    NSString *result_path = [REQUESTS stringByAppendingPathComponent:[base stringByAppendingString:@".result"]];
    NSString *log_path = [REQUESTS stringByAppendingPathComponent:[base stringByAppendingString:@".log"]];
    NSString *text = [NSString stringWithContentsOfFile:request_path encoding:NSUTF8StringEncoding error:NULL];
    NSDictionary *request = parse_request(text ? text : @"");
    NSString *kind = [request objectForKey:@"kind"];
    NSString *path = [request objectForKey:@"path"];
    NSString *package_type = [request objectForKey:@"package-type"];
    NSMutableDictionary *state = [NSMutableDictionary dictionary];
    report([NSString stringWithFormat:@"INSTALLER request %@\n", name]);
    if (!path) {
        [state setObject:@"the request names no path" forKey:@"error"];
    } else if ([kind isEqualToString:@"deb"]) {
        run_dpkg(path, log_path, state);
    } else if ([kind isEqualToString:@"app"] || [kind isEqualToString:@"ipa"]) {
        install_application(path, package_type, state);
    } else {
        [state setObject:[NSString stringWithFormat:@"unknown request kind '%@'", kind ? kind : @""] forKey:@"error"];
    }
    report([NSString stringWithFormat:@"INSTALLER result %@\n", [state objectForKey:@"error"] ? [state objectForKey:@"error"] : @"installed"]);
    write_result(result_path, state);
}

static void serve(void)
{
    NSFileManager *files = [NSFileManager defaultManager];
    for (;;) {
        @autoreleasepool {
            NSArray *names = [files contentsOfDirectoryAtPath:REQUESTS error:NULL];
            for (NSString *name in names) {
                if (![name hasSuffix:@".request"])
                    continue;
                NSString *base = [name substringToIndex:[name length] - [@".request" length]];
                NSString *result = [REQUESTS stringByAppendingPathComponent:[base stringByAppendingString:@".result"]];
                if ([files fileExistsAtPath:result])
                    continue;
                handle(name);
            }
        }
        usleep(500000);
    }
}

int main(void)
{
    if (fork() != 0)
        return 0;
    setsid();
    @autoreleasepool {
        [[NSFileManager defaultManager] createDirectoryAtPath:FOLDER withIntermediateDirectories:YES
                                                  attributes:@{NSFilePosixPermissions: @0755} error:NULL];
        [[NSFileManager defaultManager] createDirectoryAtPath:REQUESTS withIntermediateDirectories:YES
                                                  attributes:@{NSFilePosixPermissions: @0777} error:NULL];
        report(@"INSTALLER ready\n");
        serve();
    }
    return 0;
}
