/* SPDX-License-Identifier: BSD-2-Clause-Patent */
#include "CellularConfig.h"
#include <arpa/inet.h>
#include <errno.h>

/* Apple configd 585b7f2f SCDynamicStore.h:153-198,351-366 and
 * Plugins/IPMonitor/ip_plugin.c:2789,3346,4818. Publish only a transient
 * service. configd owns route selection among it and existing services. */
static void release(CFTypeRef object)
{
	if (object)
		CFRelease(object);
}

static CFStringRef string(const char *s)
{
	return CFStringCreateWithCString(NULL, s, kCFStringEncodingASCII);
}

static CFStringRef ip_string(int v6, const uint8_t *address)
{
	char text[INET6_ADDRSTRLEN];
	return inet_ntop(v6 ? AF_INET6 : AF_INET, address, text, sizeof text) ? string(text) : NULL;
}

/* Consume a newly created CoreFoundation object. */
static int put(CFMutableDictionaryRef dict, CFStringRef key, CFTypeRef value, int array)
{
	if (!value)
		return 0;
	CFArrayRef list = array ? CFArrayCreate(NULL, &value, 1, &kCFTypeArrayCallBacks) : NULL;
	int ok = !array || list;
	if (ok)
		CFDictionarySetValue(dict, key, array ? list : value);
	release(list);
	CFRelease(value);
	return ok;
}

static CFMutableDictionaryRef dictionary(void)
{
	return CFDictionaryCreateMutable(NULL, 0, &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);
}

static int entity(CFMutableDictionaryRef changes, CFStringRef service, CFStringRef type, CFDictionaryRef value)
{
	CFStringRef key = SCDynamicStoreKeyCreateNetworkServiceEntity(NULL, kSCDynamicStoreDomainState, service, type);
	if (!key)
		return 0;
	CFDictionarySetValue(changes, key, value);
	CFRelease(key);
	return 1;
}

static int addresses(CFMutableDictionaryRef state, const struct cell_address *address)
{
	const struct cell_ip_settings *ip = &address->ip;
	int v6 = ip->family == CELL_MAP_IPV6;
	if (!put(state, kSCPropInterfaceName, string(address->name), 0) ||
	    !put(state, v6 ? kSCPropNetIPv6Addresses : kSCPropNetIPv4Addresses, ip_string(v6, ip->address), 1))
		return 0;
	if (v6) {
		int prefix = ip->prefix;
		if (!put(state, kSCPropNetIPv6PrefixLength, CFNumberCreate(NULL, kCFNumberIntType, &prefix), 1))
			return 0;
	} else {
		uint8_t mask[4] = { 0 };
		for (unsigned i = 0; i < ip->prefix && i < 32; i++)
			mask[i / 8] |= 0x80u >> (i % 8);
		if (!put(state, kSCPropNetIPv4SubnetMasks, ip_string(0, mask), 1))
			return 0;
	}
	if (ip->has_gateway) {
		if (!put(state, v6 ? kSCPropNetIPv6Router : kSCPropNetIPv4Router, ip_string(v6, ip->gateway), 0))
			return 0;
		if ((!v6 || ip->prefix == 128) &&
		    !put(state, v6 ? kSCPropNetIPv6DestAddresses : kSCPropNetIPv4DestAddresses,
			 ip_string(v6, ip->gateway), 1))
			return 0;
	}
	return 1;
}

static int dns(CFMutableDictionaryRef changes, CFStringRef id, const struct cell_address *address)
{
	const struct cell_ip_settings *ip = &address->ip;
	if (!ip->dns_mask)
		return 1;
	CFMutableArrayRef servers = CFArrayCreateMutable(NULL, 0, &kCFTypeArrayCallBacks);
	CFMutableDictionaryRef state = dictionary();
	int ok = servers && state && put(state, kSCPropInterfaceName, string(address->name), 0);
	for (unsigned i = 0; ok && i < 2; i++) {
		if (!(ip->dns_mask & (1u << i)))
			continue;
		CFStringRef server = ip_string(ip->family == CELL_MAP_IPV6, ip->dns[i]);
		if (server) {
			CFArrayAppendValue(servers, server);
			CFRelease(server);
		} else {
			ok = 0;
		}
	}
	if (ok && CFArrayGetCount(servers)) {
		CFDictionarySetValue(state, kSCPropNetDNSServerAddresses, servers);
		ok = entity(changes, id, kSCEntNetDNS, state);
	} else {
		ok = 0;
	}
	release(state);
	release(servers);
	return ok;
}

int cell_config_install(struct cell_config *c, unsigned index, const struct cell_ip_settings *ip)
{
	if (!c || c->store || c->service)
		return EINVAL;
	return cell_address_add(&c->address, index, ip);
}

int cell_config_publish(struct cell_config *c, uint64_t generation)
{
	if (!c || c->store || c->service)
		return EINVAL;
	int err = cell_address_ready(&c->address, generation);
	if (err)
		return err;
	CFUUIDRef uuid = CFUUIDCreate(NULL);
	CFStringRef id = uuid ? CFUUIDCreateString(NULL, uuid) : NULL;
	CFStringRef type = c->address.ip.family == CELL_MAP_IPV4 ? kSCEntNetIPv4 : kSCEntNetIPv6;
	CFMutableDictionaryRef options = dictionary(), changes = dictionary(), state = dictionary();
	SCDynamicStoreRef store = NULL;
	err = ENOMEM;
	if (id && options && changes && state && addresses(state, &c->address) &&
	    entity(changes, id, type, state) && dns(changes, id, &c->address)) {
		CFDictionarySetValue(options, kSCDynamicStoreUseSessionKeys, kCFBooleanTrue);
		store = SCDynamicStoreCreateWithOptions(NULL, CFSTR("Sm8750Cellular"), options, NULL, NULL);
		err = EIO;
		if (store && SCDynamicStoreSetMultiple(store, changes, NULL, NULL)) {
			err = cell_address_ready(&c->address, generation);
			if (!err) {
				c->service = id;
				c->store = store;
			}
		}
	}
	if (err) {
		release(store);
		release(id);
	}
	release(options);
	release(state);
	release(changes);
	release(uuid);
	return err;
}

int cell_config_read(const struct cell_config *c, uint64_t generation, struct cell_network *network)
{
	if (!network)
		return EINVAL;
	*network = (struct cell_network){ 0 };
	if (!c || !c->store || !c->service)
		return ENXIO;
	int err = cell_address_ready(&c->address, generation);
	if (err)
		return err;
	CFStringRef name = string(c->address.name);
	if (!name)
		return ENOMEM;
	err = cell_network_service_read(c->service, name, network) ? EIO : 0;
	CFRelease(name);
	return err;
}

int cell_config_withdraw(struct cell_config *c, uint64_t generation)
{
	if (!c || !generation || c->address.ip.generation != generation)
		return EINVAL;
	release(c->store);
	release(c->service);
	c->store = NULL;
	c->service = NULL;
	return cell_address_remove(&c->address, generation);
}
