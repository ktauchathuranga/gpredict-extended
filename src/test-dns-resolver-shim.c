#define _GNU_SOURCE

#include <dlfcn.h>
#include <errno.h>
#include <netdb.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
#include <fcntl.h>

typedef int (*GetaddrinfoFunc)(const char *, const char *,
                               const struct addrinfo *, struct addrinfo **);

int
getaddrinfo(const char *node, const char *service,
            const struct addrinfo *hints, struct addrinfo **result)
{
    const char *target = getenv("GPREDICT_DNS_TEST_HOST");
    const char *delay_text = getenv("GPREDICT_DNS_TEST_DELAY_MS");
    const char *marker = getenv("GPREDICT_DNS_TEST_MARKER");
    const char *notify_text = getenv("GPREDICT_DNS_TEST_NOTIFY_FD");

    if (node != NULL && target != NULL && strcmp(node, target) == 0)
    {
        long delay_ms = delay_text != NULL ? strtol(delay_text, NULL, 10) : 0;

        if (marker != NULL)
        {
            int fd = open(marker, O_WRONLY | O_CREAT | O_APPEND, 0600);
            if (fd >= 0)
            {
                (void) write(fd, "resolve\n", 8);
                close(fd);
            }
        }
        if (notify_text != NULL)
        {
            int fd = (int) strtol(notify_text, NULL, 10);
            (void) write(fd, "R", 1);
        }
        if (delay_ms > 0)
        {
            struct timespec remaining = {
                delay_ms / 1000,
                (delay_ms % 1000) * 1000000L
            };

            while (nanosleep(&remaining, &remaining) != 0 && errno == EINTR)
                ;
        }
        return EAI_AGAIN;
    }

    {
        void *symbol = dlsym(RTLD_NEXT, "getaddrinfo");
        GetaddrinfoFunc real_getaddrinfo = NULL;

        memcpy(&real_getaddrinfo, &symbol, sizeof(real_getaddrinfo));
        if (real_getaddrinfo == NULL)
            return EAI_FAIL;
        return real_getaddrinfo(node, service, hints, result);
    }
}
