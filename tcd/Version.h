#pragma once

// the tcd version: the urfd-ng release it belongs to (urfd, tcd and dashboard
// share one version, set in reflector/Version.h), for the start message, the
// stats JSON, the monitor web page and tcdmon
#ifdef URFD_VERSION_H
#include URFD_VERSION_H		// the Makefile's URFD_DIR
#else
#include "../reflector/Version.h"
#endif

#define TCD_VERSION_STR_(x) #x
#define TCD_VERSION_STR(x) TCD_VERSION_STR_(x)
#define TCD_VERSION TCD_VERSION_STR(URFD_VERSION_MAJOR) "." TCD_VERSION_STR(URFD_VERSION_MINOR) "." TCD_VERSION_STR(URFD_VERSION_REVISION)
