/*
 * SPDX-License-Identifier: APSL-2.0
 *
 * Round 176: the interfaces themselves (b2l_user_ethernet.h says what for). Included by b2l_net.c, whose way of making en0 this
 * is: made with the kernel's interface KPI, all of the stock Ethernet's framing, DHCP through BPF.
 *
 * An interface is made the first time somebody asks for it and never taken away: the next one who asks gets the same, with
 * its own address. Without a program behind it it is down, and what the stack gives it is dropped.
 */
#include <sys/kern_control.h>
#include "b2l_user_ethernet.h"

/* iokit/Kernel/arm/B2LUserEthernet.cpp: the program's port is told that something changed. Never waits. */
extern void b2l_user_ethernet_changed(void *client);

bool b2l_user_ethernet_address(const void *address, size_t bytes);
int b2l_ueth_make(void *client, const uint8_t address[6], uint32_t mtu, char *name, size_t room, unsigned *unit);
void b2l_ueth_known(int place, uint64_t id);
void b2l_ueth_link(int place, int up);
int b2l_ueth_enabled(int place);
void b2l_ueth_leave(int place);

static LCK_MTX_DECLARE(b2l_ueth_lock, &b2l_net_lck_grp);
static struct b2l_ueth_place b2l_ueth[B2L_UETH_PLACES];
static ifnet_t b2l_ueth_ifp[B2L_UETH_PLACES];
static kern_ctl_ref b2l_ueth_ctl;
static struct { uint64_t in, out, lost_in, lost_out; } b2l_ueth_count[B2L_UETH_PLACES];

/* From the stack to the program: a whole frame is one message. */
static errno_t
b2l_ueth_output(ifnet_t ifp, mbuf_t packet)
{
	const uintptr_t place = (uintptr_t)ifnet_softc(ifp);
	const size_t length = mbuf_pkthdr_len(packet);
	uint32_t unit = 0;

	lck_mtx_lock(&b2l_ueth_lock);
	if (b2l_ueth_open(&b2l_ueth[place]) && b2l_ueth_length(length, ifnet_mtu(ifp))) {
		unit = b2l_ueth[place].unit;
	}
	lck_mtx_unlock(&b2l_ueth_lock);
	if (unit != 0) {
		bpf_tap_out(ifp, DLT_EN10MB, packet, NULL, 0);
	}
	if (unit == 0 || ctl_enqueuembuf(b2l_ueth_ctl, unit, packet, CTL_DATA_EOR) != 0) {
		b2l_ueth_count[place].lost_out++;
		ifnet_stat_increment_out(ifp, 0, 0, 1);
		mbuf_freem(packet);
		return 0;
	}
	b2l_ueth_count[place].out++;
	ifnet_stat_increment_out(ifp, 1, (uint32_t)length, 0);
	return 0;
}

/* From the program to the stack, in one piece as b2l_net_input() has it, and for the same reason. */
static errno_t
b2l_ueth_send(__unused kern_ctl_ref ctl, uint32_t unit, __unused void *info, mbuf_t message, __unused int flags)
{
	const size_t length = mbuf_pkthdr_len(message);
	struct ifnet_stat_increment_param stats = { .packets_in = 1, .bytes_in = (uint32_t)length };
	mbuf_t packet = NULL;
	ifnet_t ifp = NULL;
	char *header;
	int place;

	lck_mtx_lock(&b2l_ueth_lock);
	place = b2l_ueth_of(b2l_ueth, B2L_UETH_PLACES, unit);
	if (place >= 0 && b2l_ueth_open(&b2l_ueth[place])) {
		ifp = b2l_ueth_ifp[place];
	}
	lck_mtx_unlock(&b2l_ueth_lock);
	if (ifp == NULL || !b2l_ueth_length(length, ifnet_mtu(ifp)) || mbuf_gethdr(MBUF_WAITOK, MBUF_TYPE_DATA, &packet) != 0) {
		goto lost;
	}
	if (mbuf_mclget(MBUF_WAITOK, MBUF_TYPE_DATA, &packet) != 0 || !(mbuf_flags(packet) & MBUF_EXT) || mbuf_maxlen(packet) < length ||
	    mbuf_copydata(message, 0, length, mbuf_data(packet)) != 0) {
		mbuf_freem(packet);
		goto lost;
	}
	mbuf_freem(message);
	mbuf_setlen(packet, length);
	mbuf_pkthdr_setlen(packet, length);
	header = mbuf_data(packet);
	mbuf_pkthdr_setrcvif(packet, ifp);
	mbuf_pkthdr_setheader(packet, header);
	mbuf_pkthdr_adjustlen(packet, -ETHER_HDR_LEN);
	mbuf_setdata(packet, header + ETHER_HDR_LEN, length - ETHER_HDR_LEN);
	bpf_tap_in(ifp, DLT_EN10MB, packet, header, ETHER_HDR_LEN);
	b2l_ueth_count[place].in++;
	ifnet_input(ifp, packet, &stats);
	return 0;
lost:
	if (place >= 0) {
		b2l_ueth_count[place].lost_in++;
	}
	mbuf_freem(message);
	return 0;                               /* a network loses frames; the program goes on */
}

static errno_t
b2l_ueth_connect(__unused kern_ctl_ref ctl, __unused struct sockaddr_ctl *sac, void **info)
{
	*info = NULL;
	return 0;                               /* whose it is it says next; until then nothing goes through it */
}

static errno_t
b2l_ueth_disconnect(__unused kern_ctl_ref ctl, uint32_t unit, __unused void *info)
{
	lck_mtx_lock(&b2l_ueth_lock);
	const int place = b2l_ueth_of(b2l_ueth, B2L_UETH_PLACES, unit);
	if (place >= 0) {
		b2l_ueth[place].unit = 0;
	}
	lck_mtx_unlock(&b2l_ueth_lock);
	return 0;
}

static errno_t
b2l_ueth_setopt(__unused kern_ctl_ref ctl, uint32_t unit, __unused void *info, int option, void *data, size_t bytes)
{
	uint64_t id = 0;

	if (option != B2L_UETH_OPTION_ID || data == NULL || bytes != sizeof(id)) {
		return EINVAL;
	}
	memcpy(&id, data, sizeof(id));
	lck_mtx_lock(&b2l_ueth_lock);
	const int place = b2l_ueth_bind(b2l_ueth, B2L_UETH_PLACES, id, proc_selfpid(), unit);
	lck_mtx_unlock(&b2l_ueth_lock);
	if (place < 0) {
		printf("B2L BT NET: a socket of pid %d is for no interface of its own: refused\n", proc_selfpid());
	}
	return place >= 0 ? 0 : ENOENT;
}

static errno_t
b2l_ueth_ioctl(ifnet_t ifp, u_long command, void *data)
{
	const uintptr_t place = (uintptr_t)ifnet_softc(ifp);
	const int media[] = { IFM_ETHER | IFM_AUTO };
	struct ifreq *request = data;
	struct ifmediareq *media_request = data;
	user_addr_t list;

	switch (command) {
	case SIOCSIFADDR:
		ifnet_set_flags(ifp, IFF_UP, IFF_UP);
		return 0;
	case SIOCSIFFLAGS:
		ifnet_set_flags(ifp, (ifnet_flags(ifp) & IFF_UP) ? IFF_RUNNING : 0, IFF_RUNNING);
		lck_mtx_lock(&b2l_ueth_lock);
		if (b2l_ueth[place].client != NULL) {
			b2l_user_ethernet_changed(b2l_ueth[place].client);
		}
		lck_mtx_unlock(&b2l_ueth_lock);
		return 0;
	case SIOCGIFMEDIA32:
	case SIOCGIFMEDIA64:
		list = command == SIOCGIFMEDIA64 ? ((struct ifmediareq64 *)media_request)->ifmu_ulist :
		    CAST_USER_ADDR_T(((struct ifmediareq32 *)media_request)->ifmu_ulist);
		media_request->ifm_active = media_request->ifm_current = media[0];
		media_request->ifm_mask = 0;
		media_request->ifm_status = IFM_AVALID | (b2l_ueth[place].link ? IFM_ACTIVE : 0);
		if (list != USER_ADDR_NULL && media_request->ifm_count > 0 && copyout(media, list, sizeof(media)) != 0) {
			return EFAULT;
		}
		media_request->ifm_count = 1;
		return 0;
	case SIOCGIFDEVMTU:
		request->ifr_devmtu.ifdm_current = ifnet_mtu(ifp);
		request->ifr_devmtu.ifdm_max = B2L_UETH_MTU;
		request->ifr_devmtu.ifdm_min = IF_MINMTU;
		return 0;
	case SIOCSIFMTU:
		return request->ifr_mtu > (int)B2L_UETH_MTU || request->ifr_mtu < IF_MINMTU ? EINVAL :
		       ifnet_set_mtu(ifp, (uint32_t)request->ifr_mtu);
	case SIOCADDMULTI:
	case SIOCDELMULTI:
		return 0;                       /* the other end gets every group's */
	default:
		return EOPNOTSUPP;
	}
}

static ifnet_t
b2l_ueth_attach(uintptr_t place)
{
	char uniqueid[] = "b2l-user-ethernet-0";
	struct ifnet_init_eparams init = {
		.ver = IFNET_INIT_CURRENT_VERSION,
		.len = sizeof(init),
		.flags = IFNET_INIT_LEGACY | IFNET_INIT_NX_NOAUTO,
		.uniqueid = uniqueid,
		.uniqueid_len = sizeof(uniqueid) - 1,
		.name = "en",
		.unit = B2L_UETH_FIRST_UNIT + (uint32_t)place,
		.softc = (void *)place,
		.family = IFNET_FAMILY_ETHERNET,
		.subfamily = IFNET_SUBFAMILY_BLUETOOTH,
		.type = IFT_ETHER,
		.output = b2l_ueth_output,
		.demux = ether_demux,
		.add_proto = ether_add_proto,
		.del_proto = ether_del_proto,
		.check_multi = ether_check_multi,
		.framer_extended = ether_frameout_extended,
		.ioctl = b2l_ueth_ioctl,
		.broadcast_addr = etherbroadcastaddr,
		.broadcast_len = ETHER_ADDR_LEN,
	};
	ifnet_t ifp = NULL;
	errno_t error;

	uniqueid[sizeof(uniqueid) - 2] = (char)('0' + place);
	if ((error = ifnet_allocate_extended(&init, &ifp)) != 0) {
		printf("B2L BT NET: an interface cannot be made: error %d\n", error);
		return NULL;
	}
	ifnet_set_capabilities_enabled(ifp, 0, -1);
	ifnet_set_addrlen(ifp, ETHER_ADDR_LEN);
	ifnet_set_baudrate(ifp, 2 * 1000 * 1000);
	ifnet_set_mtu(ifp, B2L_UETH_MTU);
	ifnet_set_flags(ifp, IFF_BROADCAST | IFF_MULTICAST | IFF_SIMPLEX, 0xffff);
	ifnet_set_hdrlen(ifp, ETHER_HDR_LEN);
	ifnet_set_offload(ifp, 0);
	if ((error = ifnet_attach(ifp, NULL)) != 0) {
		printf("B2L BT NET: an interface cannot be attached: error %d\n", error);
		ifnet_release(ifp);
		return NULL;
	}
	bpfattach(ifp, DLT_EN10MB, ETHER_HDR_LEN);
	return ifp;
}

bool
b2l_user_ethernet_address(const void *address, size_t bytes)
{
	return b2l_ueth_address(address, bytes);
}

/* An interface for this client: its place, its name; -1: none. One program at a time comes here (the service sees to it). */
int
b2l_ueth_make(void *client, const uint8_t address[6], uint32_t mtu, char *name, size_t room, unsigned *unit)
{
	lck_mtx_lock(&b2l_ueth_lock);
	const int place = b2l_ueth_take(b2l_ueth, B2L_UETH_PLACES, client, proc_selfpid());
	lck_mtx_unlock(&b2l_ueth_lock);
	if (place < 0) {
		return -1;
	}
	if (b2l_ueth_ctl == NULL) {
		struct kern_ctl_reg control = {
			.ctl_name = B2L_UETH_CONTROL,
			.ctl_sendsize = 65536,
			.ctl_recvsize = 65536,
			.ctl_connect = b2l_ueth_connect,
			.ctl_disconnect = b2l_ueth_disconnect,
			.ctl_send = b2l_ueth_send,
			.ctl_setopt = b2l_ueth_setopt,
		};
		const errno_t error = ctl_register(&control, &b2l_ueth_ctl);
		if (error != 0) {
			printf("B2L BT NET: no way for its frames: error %d\n", error);
			b2l_ueth_ctl = NULL;
			b2l_ueth_leave(place);
			return -1;
		}
	}
	if (b2l_ueth_ifp[place] == NULL && (b2l_ueth_ifp[place] = b2l_ueth_attach((uintptr_t)place)) == NULL) {
		b2l_ueth_leave(place);
		return -1;
	}
	ifnet_set_lladdr(b2l_ueth_ifp[place], address, ETHER_ADDR_LEN);
	ifnet_set_mtu(b2l_ueth_ifp[place], b2l_ueth_mtu(mtu));
	bzero(&b2l_ueth_count[place], sizeof(b2l_ueth_count[place]));
	*unit = ifnet_unit(b2l_ueth_ifp[place]);
	snprintf(name, room, "%s%u", ifnet_name(b2l_ueth_ifp[place]), *unit);
	return place;
}

void
b2l_ueth_known(int place, uint64_t id)
{
	lck_mtx_lock(&b2l_ueth_lock);
	b2l_ueth[place].id = id;
	lck_mtx_unlock(&b2l_ueth_lock);
}

void
b2l_ueth_link(int place, int up)
{
	lck_mtx_lock(&b2l_ueth_lock);
	const bool changed = b2l_ueth[place].link != (up != 0);
	b2l_ueth[place].link = up != 0;
	lck_mtx_unlock(&b2l_ueth_lock);
	if (changed) {
		b2l_net_link_event(b2l_ueth_ifp[place], up ? KEV_DL_LINK_ON : KEV_DL_LINK_OFF);
		printf("B2L BT NET: %s%u: the link is %s\n", ifnet_name(b2l_ueth_ifp[place]), ifnet_unit(b2l_ueth_ifp[place]),
		    up ? "up" : "down");
	}
}

int
b2l_ueth_enabled(int place)
{
	return (ifnet_flags(b2l_ueth_ifp[place]) & IFF_UP) != 0;
}

/* The program is done with it, or gone. */
void
b2l_ueth_leave(int place)
{
	const ifnet_t ifp = b2l_ueth_ifp[place];

	if (ifp != NULL) {
		b2l_ueth_link(place, 0);
	}
	lck_mtx_lock(&b2l_ueth_lock);
	b2l_ueth[place] = (struct b2l_ueth_place){ .client = NULL };
	lck_mtx_unlock(&b2l_ueth_lock);
	if (ifp != NULL) {
		ifnet_set_flags(ifp, 0, IFF_UP | IFF_RUNNING);
		printf("B2L BT NET: %s%u: its program left it: %llu frames in, %llu out, %llu and %llu lost\n", ifnet_name(ifp),
		    ifnet_unit(ifp), b2l_ueth_count[place].in, b2l_ueth_count[place].out, b2l_ueth_count[place].lost_in,
		    b2l_ueth_count[place].lost_out);
	}
}
