/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* Host tests only. These objects describe the operations exercised by the
 * network adapter. No framework ABI declarations are used by the product. */
#ifndef CELL_TEST_SYSTEM_CONFIGURATION_H
#define CELL_TEST_SYSTEM_CONFIGURATION_H

#include <stddef.h>

typedef long CFIndex;
typedef const void *CFStringRef, *CFArrayRef, *CFDictionaryRef, *SCPreferencesRef, *SCNetworkSetRef;
typedef const struct service *SCNetworkServiceRef, *SCNetworkInterfaceRef;

#define CFSTR(s) (s)
extern const char kCFTypeArrayCallBacks;
extern CFStringRef kSCDynamicStoreDomainState, kSCEntNetIPv4, kSCEntNetIPv6;
extern CFStringRef kSCPropInterfaceName, kSCPropNetIPv4Addresses, kSCPropNetIPv6Addresses;

int CFGetTypeID(const void *value);
int CFDictionaryGetTypeID(void);
int CFArrayGetTypeID(void);
int CFEqual(const void *a, const void *b);
CFIndex CFStringGetLength(CFStringRef value);
CFIndex CFArrayGetCount(CFArrayRef array);
const void *CFArrayGetValueAtIndex(CFArrayRef array, CFIndex i);
const void *CFDictionaryGetValue(CFDictionaryRef dictionary, const void *key);
CFArrayRef CFArrayCreate(void *alloc, const void **keys, CFIndex count, const char *callbacks);
void CFRelease(const void *value);

SCPreferencesRef SCPreferencesCreate(void *alloc, CFStringRef name, CFStringRef id);
SCNetworkSetRef SCNetworkSetCopyCurrent(SCPreferencesRef preferences);
CFArrayRef SCNetworkSetCopyServices(SCNetworkSetRef set);
SCNetworkInterfaceRef SCNetworkServiceGetInterface(SCNetworkServiceRef service);
CFStringRef SCNetworkInterfaceGetBSDName(SCNetworkInterfaceRef interface);
int SCNetworkServiceGetEnabled(SCNetworkServiceRef service);
CFStringRef SCNetworkServiceGetServiceID(SCNetworkServiceRef service);
CFStringRef SCDynamicStoreKeyCreateNetworkServiceEntity(void *alloc, CFStringRef domain,
						       CFStringRef service, CFStringRef entity);
CFDictionaryRef SCDynamicStoreCopyMultiple(void *store, CFArrayRef keys, CFArrayRef patterns);

typedef const void *SCDynamicStoreRef, *CFRunLoopRef, *CFRunLoopSourceRef;
typedef struct { void *info; } SCDynamicStoreContext;
typedef void (*SCDynamicStoreCallBack)(SCDynamicStoreRef, CFArrayRef, void *);
extern CFStringRef kSCDynamicStoreDomainSetup, kSCCompAnyRegex, kSCEntNetInterface, kSCEntNetLink, kCFRunLoopCommonModes;
CFStringRef CFStringCreateCopy(void *alloc, CFStringRef name);
SCDynamicStoreRef SCDynamicStoreCreate(void *alloc, CFStringRef name, SCDynamicStoreCallBack cb,
				     SCDynamicStoreContext *ctx);
CFStringRef SCDynamicStoreKeyCreateNetworkInterfaceEntity(void *alloc, CFStringRef domain, CFStringRef name,
							 CFStringRef entity);
int SCDynamicStoreSetNotificationKeys(SCDynamicStoreRef store, CFArrayRef keys, CFArrayRef patterns);
CFRunLoopSourceRef SCDynamicStoreCreateRunLoopSource(void *alloc, SCDynamicStoreRef store, CFIndex order);
CFRunLoopRef CFRunLoopGetCurrent(void);
void CFRunLoopAddSource(CFRunLoopRef loop, CFRunLoopSourceRef source, CFStringRef modes);
void CFRunLoopSourceInvalidate(CFRunLoopSourceRef source);

#endif
