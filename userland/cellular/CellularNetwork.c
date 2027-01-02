/* SPDX-License-Identifier: BSD-2-Clause-Patent */
#include "CellularNetwork.h"

/* A service may have moved between the preference and state snapshots.
 * Match the interface again and count the addresses without reading them. */
static int configured(CFDictionaryRef values, CFStringRef key, CFStringRef bsd_name, CFStringRef addresses)
{
	CFDictionaryRef state = CFDictionaryGetValue(values, key);

	if (!state || CFGetTypeID(state) != CFDictionaryGetTypeID())
		return 0;
	CFStringRef interface = CFDictionaryGetValue(state, kSCPropInterfaceName);
	CFArrayRef array = CFDictionaryGetValue(state, addresses);

	return interface && CFEqual(interface, bsd_name) && array &&
	       CFGetTypeID(array) == CFArrayGetTypeID() && CFArrayGetCount(array) > 0;
}

int cell_network_service_read(CFStringRef service, CFStringRef name, struct cell_network *network)
{
	if (!network)
		return -1;
	*network = (struct cell_network){ 0 };
	if (!service || !name)
		return -1;
	CFStringRef v4 = SCDynamicStoreKeyCreateNetworkServiceEntity(NULL, kSCDynamicStoreDomainState,
								    service, kSCEntNetIPv4);
	CFStringRef v6 = SCDynamicStoreKeyCreateNetworkServiceEntity(NULL, kSCDynamicStoreDomainState,
								    service, kSCEntNetIPv6);
	const void *keys[] = { v4, v6 };
	CFArrayRef wanted = v4 && v6 ? CFArrayCreate(NULL, keys, 2, &kCFTypeArrayCallBacks) : NULL;
	CFDictionaryRef state = wanted ? SCDynamicStoreCopyMultiple(NULL, wanted, NULL) : NULL;
	int result = -1;

	if (state) {
		network->enabled = 1;
		network->ipv4 = configured(state, v4, name, kSCPropNetIPv4Addresses);
		network->ipv6 = configured(state, v6, name, kSCPropNetIPv6Addresses);
		result = 0;
		CFRelease(state);
	}
	if (wanted)
		CFRelease(wanted);
	if (v6)
		CFRelease(v6);
	if (v4)
		CFRelease(v4);
	return result;
}

int cell_network_read(CFStringRef bsd_name, struct cell_network *network)
{
	if (!network)
		return -1;
	*network = (struct cell_network){ 0 };
	if (!bsd_name || !CFStringGetLength(bsd_name))
		return -1;

	SCPreferencesRef prefs = SCPreferencesCreate(NULL, CFSTR("Sm8750Cellular"), NULL);
	SCNetworkSetRef set = prefs ? SCNetworkSetCopyCurrent(prefs) : NULL;
	CFArrayRef services = set ? SCNetworkSetCopyServices(set) : NULL;
	CFStringRef matched = NULL;
	int result = -1;

	if (!services)
		goto done;
	for (CFIndex i = 0; i < CFArrayGetCount(services); i++) {
		SCNetworkServiceRef service = (SCNetworkServiceRef)CFArrayGetValueAtIndex(services, i);
		SCNetworkInterfaceRef interface = SCNetworkServiceGetInterface(service);
		CFStringRef name = interface ? SCNetworkInterfaceGetBSDName(interface) : NULL;

		if (!name || !CFEqual(name, bsd_name) || !SCNetworkServiceGetEnabled(service))
			continue;
		if (matched)
			goto done;
		matched = SCNetworkServiceGetServiceID(service);
		if (!matched)
			goto done;
	}
	result = matched ? cell_network_service_read(matched, bsd_name, network) : 0;
done:
	if (services)
		CFRelease(services);
	if (set)
		CFRelease(set);
	if (prefs)
		CFRelease(prefs);
	return result;
}

enum cell_data cell_macos_data_state(const struct cell_status *status, CFStringRef bsd_name)
{
	struct cell_network network;
	int err = cell_network_read(bsd_name, &network);

	return cell_data_state(status, err ? NULL : &network);
}

/* A recreated service can have a new key for the same BSD interface.
 * Subscribe to changes of service membership and address families. Only
 * the service matched again by cell_network_read contributes any values. */
static int subscribe(SCDynamicStoreRef store, CFStringRef name)
{
	CFStringRef link = SCDynamicStoreKeyCreateNetworkInterfaceEntity(NULL, kSCDynamicStoreDomainState,
									name, kSCEntNetLink);
	CFStringRef setup = SCDynamicStoreKeyCreateNetworkServiceEntity(NULL, kSCDynamicStoreDomainSetup,
								       kSCCompAnyRegex, kSCEntNetInterface);
	CFStringRef v4 = SCDynamicStoreKeyCreateNetworkServiceEntity(NULL, kSCDynamicStoreDomainState,
								    kSCCompAnyRegex, kSCEntNetIPv4);
	CFStringRef v6 = SCDynamicStoreKeyCreateNetworkServiceEntity(NULL, kSCDynamicStoreDomainState,
								    kSCCompAnyRegex, kSCEntNetIPv6);
	const void *exact[] = { link, kSCDynamicStoreDomainSetup }, *matches[] = { setup, v4, v6 };
	CFArrayRef keys = link ? CFArrayCreate(NULL, exact, 2, &kCFTypeArrayCallBacks) : NULL;
	CFArrayRef patterns = setup && v4 && v6 ? CFArrayCreate(NULL, matches, 3, &kCFTypeArrayCallBacks) : NULL;
	int ok = keys && patterns && SCDynamicStoreSetNotificationKeys(store, keys, patterns);

	if (patterns)
		CFRelease(patterns);
	if (keys)
		CFRelease(keys);
	if (v6)
		CFRelease(v6);
	if (v4)
		CFRelease(v4);
	if (setup)
		CFRelease(setup);
	if (link)
		CFRelease(link);
	return ok;
}

static void network_changed(SCDynamicStoreRef store, CFArrayRef keys, void *context)
{
	struct cell_network_watch *watch = context;
	struct cell_network network;

	(void)keys;
	if (!store || store != watch->store)
		return;
	int valid = !cell_network_read(watch->name, &network);

	if (watch->seen && valid == watch->valid && (!valid ||
	    (watch->last.enabled == network.enabled && watch->last.ipv4 == network.ipv4 && watch->last.ipv6 == network.ipv6)))
		return;
	watch->last = network;
	watch->valid = valid;
	watch->seen = 1;
	watch->changed(watch->context, valid ? &network : NULL);
}

void cell_network_cancel(struct cell_network_watch *watch)
{
	if (!watch)
		return;
	if (watch->source) {
		CFRunLoopSourceInvalidate(watch->source);
		CFRelease(watch->source);
	}
	if (watch->store)
		CFRelease(watch->store);
	if (watch->name)
		CFRelease(watch->name);
	*watch = (struct cell_network_watch){ 0 };
}

int cell_network_observe(struct cell_network_watch *watch, CFStringRef name,
			 cell_network_changed changed, void *context)
{
	SCDynamicStoreContext info = { .info = watch };

	if (!watch || watch->store || !name || !CFStringGetLength(name) || !changed)
		return -1;
	watch->name = CFStringCreateCopy(NULL, name);
	if (!watch->name)
		return -1;
	watch->store = SCDynamicStoreCreate(NULL, CFSTR("Sm8750Cellular"), network_changed, &info);
	if (watch->store && subscribe(watch->store, watch->name))
		watch->source = SCDynamicStoreCreateRunLoopSource(NULL, watch->store, 0);
	if (!watch->source) {
		cell_network_cancel(watch);
		return -1;
	}
	watch->changed = changed;
	watch->context = context;
	CFRunLoopAddSource(CFRunLoopGetCurrent(), watch->source, kCFRunLoopCommonModes);
	network_changed(watch->store, NULL, watch);
	return 0;
}
