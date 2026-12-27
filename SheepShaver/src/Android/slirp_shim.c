/*
 *  slirp_shim.c - Android glue for the vendored slirp library
 *
 *  slirp's socket.c calls PrefsFindStringC() to read the Basilisk II
 *  "host_domain" preference (hosts whose DNS requests are answered from
 *  the host resolver instead of forwarded). The Android port has no such
 *  preference; returning NULL keeps host_resolved_domain_suffixes empty,
 *  which turns the feature off - every DNS query is forwarded to the
 *  configured upstream server, which is what we want.
 */

#include <stddef.h>

const char *PrefsFindStringC(const char *name, int index)
{
        (void)name;
        (void)index;
        return NULL;
}
