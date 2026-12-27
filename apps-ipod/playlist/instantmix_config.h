#ifndef INSTANTMIX_CONFIG_H
#define INSTANTMIX_CONFIG_H
#include "config.h"

/* Only the iPod Video test firmware and the Linux simulator publish mixes.
 * Keep the module list in apps-ipod/SOURCES in step with this guard. */
#if (defined(SIMULATOR) && defined(__linux__)) || \
    (defined(IPOD_VIDEO) && (CONFIG_PLATFORM & PLATFORM_NATIVE) && !defined(BOOTLOADER))
#define HAVE_INSTANTMIX_PLAYBACK
#endif
#endif
