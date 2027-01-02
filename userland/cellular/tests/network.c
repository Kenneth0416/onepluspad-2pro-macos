/* SPDX-License-Identifier: BSD-2-Clause-Patent */
#include "CellularNetwork.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>

struct service { const char *name; int enabled; };
static struct service services[] = { { "en0", 1 }, { "rmnet0", 1 }, { "rmnet0", 0 } };
static const char *interface = "rmnet0";
static unsigned live, created, fail_on, count4, count6;
static int wrong_type, fail_subscribe, scheduled;
static char session, source, loop, keys_list, patterns_list;
static SCDynamicStoreCallBack notify;
static void *cookie;
CFStringRef kSCDynamicStoreDomainSetup = "Setup", kSCCompAnyRegex = "[^/]+";
CFStringRef kSCEntNetInterface = "Interface", kSCEntNetLink = "Link", kCFRunLoopCommonModes = "common";
static char current, preferences, wanted, states, v4, v6, a4, a6;
const char kCFTypeArrayCallBacks = 0;
CFStringRef kSCDynamicStoreDomainState = "State", kSCEntNetIPv4 = "IPv4", kSCEntNetIPv6 = "IPv6";
CFStringRef kSCPropInterfaceName = "InterfaceName";
CFStringRef kSCPropNetIPv4Addresses = "Addresses", kSCPropNetIPv6Addresses = "Addresses";

static const void *copy(const void *object)
{
	if (++created == fail_on)
		return NULL;
	live++;
	return object;
}

void CFRelease(const void *value)
{
	assert(value && live);
	live--;
}

SCPreferencesRef SCPreferencesCreate(void *alloc, CFStringRef name, CFStringRef id)
{
	assert(!alloc && name && !id);
	return copy(&preferences);
}

SCNetworkSetRef SCNetworkSetCopyCurrent(SCPreferencesRef prefs)
{
	assert(prefs == &preferences);
	return copy(&current);
}

CFArrayRef SCNetworkSetCopyServices(SCNetworkSetRef set)
{
	assert(set == &current);
	return copy(services);
}

SCNetworkInterfaceRef SCNetworkServiceGetInterface(SCNetworkServiceRef service) { return service; }
CFStringRef SCNetworkInterfaceGetBSDName(SCNetworkInterfaceRef ifp) { return ifp->name; }
int SCNetworkServiceGetEnabled(SCNetworkServiceRef service) { return service->enabled; }
CFStringRef SCNetworkServiceGetServiceID(SCNetworkServiceRef service) { return service; }

CFStringRef SCDynamicStoreKeyCreateNetworkServiceEntity(void *alloc, CFStringRef domain,
						       CFStringRef service, CFStringRef entity)
{
	assert(!alloc);
	if (service == kSCCompAnyRegex && entity == kSCEntNetInterface) {
		assert(domain == kSCDynamicStoreDomainSetup);
		return copy(entity);
	}
	assert(domain == kSCDynamicStoreDomainState);
	assert(service == services + 1 || service == kSCCompAnyRegex);
	assert(entity == kSCEntNetIPv4 || entity == kSCEntNetIPv6);
	return copy(entity);
}

CFDictionaryRef SCDynamicStoreCopyMultiple(void *store, CFArrayRef keys, CFArrayRef patterns)
{
	assert(!store && keys == &wanted && !patterns);
	return copy(&states);
}

int CFEqual(const void *a, const void *b) { return !strcmp(a, b); }
CFIndex CFStringGetLength(CFStringRef value) { return (CFIndex)strlen(value); }
int CFDictionaryGetTypeID(void) { return 1; }
int CFArrayGetTypeID(void) { return 2; }

int CFGetTypeID(const void *value)
{
	if ((value == &a4 && wrong_type == 4) || (value == &v6 && wrong_type == 6))
		return -1;
	return value == &v4 || value == &v6 ? CFDictionaryGetTypeID() : CFArrayGetTypeID();
}

CFArrayRef CFArrayCreate(void *alloc, const void **keys, CFIndex count, const char *callbacks)
{
	assert(!alloc && callbacks == &kCFTypeArrayCallBacks);
	if (count == 3) {
		assert(keys[0] == kSCEntNetInterface && keys[1] == kSCEntNetIPv4 && keys[2] == kSCEntNetIPv6);
		return copy(&patterns_list);
	}
	assert(count == 2);
	if (keys[0] == kSCEntNetLink) {
		assert(keys[1] == kSCDynamicStoreDomainSetup);
		return copy(&keys_list);
	}
	assert(keys[0] == kSCEntNetIPv4 && keys[1] == kSCEntNetIPv6);
	return copy(&wanted);
}

CFIndex CFArrayGetCount(CFArrayRef array)
{
	if (array == services)
		return 3;
	assert(array == &a4 || array == &a6);
	return array == &a4 ? count4 : count6;
}

const void *CFArrayGetValueAtIndex(CFArrayRef array, CFIndex index)
{
	assert(array == services && index >= 0 && index < 3);
	return services + index;
}

const void *CFDictionaryGetValue(CFDictionaryRef dictionary, const void *key)
{
	if (dictionary == &states)
		return key == kSCEntNetIPv4 ? &v4 : &v6;
	assert(dictionary == &v4 || dictionary == &v6);
	if (key == kSCPropInterfaceName)
		return interface;
	assert(key == kSCPropNetIPv4Addresses || key == kSCPropNetIPv6Addresses);
	return dictionary == &v4 ? &a4 : &a6;
}

CFStringRef CFStringCreateCopy(void *alloc, CFStringRef name)
{
	assert(!alloc);
	return copy(name);
}

SCDynamicStoreRef SCDynamicStoreCreate(void *alloc, CFStringRef name, SCDynamicStoreCallBack cb,
				     SCDynamicStoreContext *ctx)
{
	assert(!alloc && name && cb && ctx && ctx->info);
	notify = cb;
	cookie = ctx->info;
	return copy(&session);
}

CFStringRef SCDynamicStoreKeyCreateNetworkInterfaceEntity(void *alloc, CFStringRef domain, CFStringRef name,
							 CFStringRef entity)
{
	assert(!alloc && domain == kSCDynamicStoreDomainState && CFEqual(name, "rmnet0") && entity == kSCEntNetLink);
	return copy(entity);
}

int SCDynamicStoreSetNotificationKeys(SCDynamicStoreRef store, CFArrayRef keys, CFArrayRef patterns)
{
	assert(store == &session && keys == &keys_list && patterns == &patterns_list);
	return !fail_subscribe;
}

CFRunLoopSourceRef SCDynamicStoreCreateRunLoopSource(void *alloc, SCDynamicStoreRef store, CFIndex order)
{
	assert(!alloc && store == &session && !order);
	return copy(&source);
}

CFRunLoopRef CFRunLoopGetCurrent(void) { return &loop; }

void CFRunLoopAddSource(CFRunLoopRef current_loop, CFRunLoopSourceRef value, CFStringRef modes)
{
	assert(!scheduled && current_loop == &loop && value == &source && modes == kCFRunLoopCommonModes);
	scheduled = 1;
}

void CFRunLoopSourceInvalidate(CFRunLoopSourceRef value)
{
	assert(scheduled && value == &source);
	scheduled = 0;
}

static unsigned events, invalid;
static struct cell_network last;

static void changed(void *context, const struct cell_network *value)
{
	assert(context == &events && scheduled);
	events++;
	if (value)
		last = *value;
	else
		invalid++;
}

static void changes(void)
{
	struct cell_network_watch watch = { 0 };

	for (fail_on = 1; fail_on <= 9; fail_on++) {
		created = 0;
		assert(cell_network_observe(&watch, "rmnet0", changed, &events) < 0);
		assert(!live && !watch.store && !events && !scheduled);
	}
	fail_on = 0;
	fail_subscribe = 1;
	assert(cell_network_observe(&watch, "rmnet0", changed, &events) < 0);
	assert(!live && !scheduled);
	fail_subscribe = 0;
	assert(!cell_network_observe(&watch, "rmnet0", changed, &events));
	assert(cell_network_observe(&watch, "rmnet0", changed, &events) < 0);
	assert(events == 1 && last.enabled && last.ipv4 && last.ipv6);
	notify(&session, NULL, cookie);
	assert(events == 1);
	count4 = 0;
	notify(&session, NULL, cookie);
	assert(events == 2 && !last.ipv4 && last.ipv6);
	services[1].enabled = 0;
	notify(&session, NULL, cookie);
	assert(events == 3 && !last.enabled && !last.ipv6);
	services[1].enabled = services[2].enabled = 1;
	notify(&session, NULL, cookie);
	notify(&session, NULL, cookie);
	assert(events == 4 && invalid == 1);
	services[2].enabled = 0;
	notify(&session, NULL, cookie);
	assert(events == 5 && last.enabled && last.ipv6);
	cell_network_cancel(&watch);
	cell_network_cancel(&watch);
	assert(!scheduled && !live && !watch.store);
}

int main(void)
{
	struct cell_network n;
	struct cell_status s = {
		.source = { CELL_VALID, CELL_VALID, CELL_VALID },
		.sim = SIM_READY, .serving = { .registration = REG_REGISTERED, .packet = PS_ATTACHED },
		.bearer = PDN_UP
	};

	assert(cell_network_read(NULL, &n) == -1 && !n.enabled);
	assert(cell_macos_data_state(&s, "rmnet1") == CELL_NO_SERVICE);
	assert(cell_macos_data_state(&s, "rmnet0") == CELL_NO_IP);
	count6 = 1;
	assert(cell_macos_data_state(&s, "rmnet0") == CELL_CONFIGURED);
	s.source[CELL_WDS_SETTINGS] = CELL_VALID;
	assert(cell_macos_data_state(&s, "rmnet0") == CELL_DATA_UNKNOWN);
	s.data_families = CELL_MAP_IPV4;
	assert(cell_macos_data_state(&s, "rmnet0") == CELL_NO_IP);
	count4 = 1;
	assert(cell_macos_data_state(&s, "rmnet0") == CELL_CONFIGURED);
	assert(!cell_network_read("rmnet0", &n) && n.ipv4 && n.ipv6);
	wrong_type = 6;
	assert(!cell_network_read("rmnet0", &n) && n.ipv4 && !n.ipv6);
	wrong_type = 4;
	assert(!cell_network_read("rmnet0", &n) && !n.ipv4 && n.ipv6);
	wrong_type = 0;
	interface = "en0";
	assert(cell_macos_data_state(&s, "rmnet0") == CELL_NO_IP);
	interface = "rmnet0";
	services[1].enabled = 0;
	assert(cell_macos_data_state(&s, "rmnet0") == CELL_NO_SERVICE);
	services[1].enabled = services[2].enabled = 1;
	assert(cell_macos_data_state(&s, "rmnet0") == CELL_DATA_UNKNOWN);
	services[2].enabled = 0;
	assert(!live);
	/* Fail each Create/Copy and require release of earlier retained objects. */
	for (fail_on = 1; fail_on <= 7; fail_on++) {
		created = 0;
		assert(cell_macos_data_state(&s, "rmnet0") == CELL_DATA_UNKNOWN);
		assert(!live);
	}
	changes();
	puts("cellular: SystemConfiguration selection, address families, notifications and error paths passed");
}
