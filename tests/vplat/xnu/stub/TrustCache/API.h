/*
 * TrustCache/API.h - a stand-in for the trust-cache library's header, which
 * Apple does not publish with XNU, written for mvplat's XNU boot probe from
 * how XNU's own sources use it (bsd/kern/kern_trustcache.c,
 * libkern/libkern/amfi/amfi.h). It only lets the kernel compile: the types
 * have the members XNU touches, and initialising the runtime does nothing,
 * so no trust cache is ever loaded or found.
 */
#ifndef MVPLAT_STUB_TRUSTCACHE_API_H
#define MVPLAT_STUB_TRUSTCACHE_API_H

#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>

#define kUUIDSize 16
#define kTCEntryHashSize 20

typedef enum {
	kTCReturnSuccess = 0,
	kTCReturnError = 1,
	kTCReturnNotFound = 2,
	kTCReturnDuplicate = 3,
} TCReturnError_t;

typedef struct {
	uint32_t component;
	uint32_t error;
	uint32_t uniqueError;
} TCReturn_t;

typedef uint32_t TCType_t;
enum {
	kTCTypeInvalid = 0,
	kTCTypeLTRS,
	kTCTypeStatic,
	kTCTypeEngineering,
	kTCTypeLegacy,
	kTCTypeDTRS,
	kTCTypeCryptex1BootOS,
	kTCTypeCryptex1BootApp,
	kTCTypeTotal,
};

typedef uint32_t TCQueryType_t;
enum {
	kTCQueryTypeStatic = 0,
	kTCQueryTypeLoadable,
	kTCQueryTypeAll,
	kTCQueryTypeTotal,
};

typedef uint64_t TCCapabilities_t;
#define kTCCapabilityNone ((TCCapabilities_t)0)

typedef struct _TrustCache {
	struct _TrustCache *next;
	uint8_t uuid[kUUIDSize];
	const void *module;
	size_t moduleSize;
} TrustCache_t;

typedef struct {
	const TrustCache_t *trustCache;
	const void *trustCacheEntry;
} TrustCacheQueryToken_t;

typedef struct {
	const TrustCache_t *staticTrustCacheList;
	const TrustCache_t *engineeringTrustCacheList;
	const TrustCache_t *loadableTrustCacheList;
	bool allowSecondStaticTC;
	bool allowEngineeringTC;
	bool allowLegacyTC;
	const void *image4RT;
} TrustCacheRuntime_t;

typedef struct {
	TrustCache_t *trustCacheList;
} TrustCacheMutableRuntime_t;

/* per type: the entitlement value a process needs to load one (none here) */
typedef struct {
	const char *entitlementValue;
} TCTypeConfig_t;
static const TCTypeConfig_t TCTypeConfig[kTCTypeTotal] = {{0}};

static inline void
trustCacheInitializeRuntime(TrustCacheRuntime_t *rt, TrustCacheMutableRuntime_t *mrt,
    bool allowSecondStatic, bool allowEngineering, bool allowLegacy, const void *image4RT)
{
	if (rt) {
		rt->allowSecondStaticTC = allowSecondStatic;
		rt->allowEngineeringTC = allowEngineering;
		rt->allowLegacyTC = allowLegacy;
		rt->image4RT = image4RT;
	}
	(void)mrt;
}

#endif
