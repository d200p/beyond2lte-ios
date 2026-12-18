/* SPDX-License-Identifier: BSD-2-Clause */
/* Round 120. iOS 27's libsystem_kernel hands posix_spawn a longer attribute
 * structure than the one this kernel was built with. psa_sec_flags became 32
 * bits wide and one byte was added after it, so what follows moved by 8:
 *
 *   field                    iOS 26   iOS 27 (24B156)
 *   psa_launch_type             168      168   (the same up to here)
 *   psa_sec_flags          u16  170  u32 172
 *   sanitizer flags               -   u8 176
 *   psa_crash_count             172      180
 *   psa_throttle_timeout        176      184
 *   psa_kqworkloop_soft_limit   180      188
 *   psa_kqworkloop_hard_limit   184      192
 *   psa_conclave_mem_limit      188      196
 *   the pointers                192      200
 *   size                        248      256
 *
 * Read with the old layout, launchd's restart throttle (10 seconds by default)
 * is taken as the limit of kqworkloops, and the process that makes its eleventh
 * one is killed: boot 119 lost 153 daemons that way. The size in the argument
 * descriptor tells the two apart, so both systems run on one kernel.
 *
 * Included by kern_exec.c; tests/test_spawnattr27.py runs it on the host. */
#ifndef B2L_SPAWNATTR27_H
#define B2L_SPAWNATTR27_H

#define B2L_SPAWNATTR27_SIZE      256u
#define B2L_SPAWNATTR27_TAIL      168u    /* psa_launch_type, the last field that did not move */
#define B2L_SPAWNATTR27_SEC_FLAGS 0x1fffu /* the flags this kernel knows */

struct b2l_spawnattr27_tail {
	uint8_t  launch_type;
	uint8_t  padding1[3];
	uint32_t sec_flags;
	uint8_t  sanitizers;              /* no counterpart here: dropped */
	uint8_t  padding2[3];
	uint32_t crash_count;
	uint32_t throttle_timeout;
	uint32_t kqworkloop_soft_limit;
	uint32_t kqworkloop_hard_limit;
	uint32_t conclave_mem_limit;
};

_Static_assert(sizeof(struct b2l_spawnattr27_tail) == 32, "iOS 27 spawn attributes end at 200");
_Static_assert(sizeof(struct _posix_spawnattr) == 248, "iOS 26 spawn attributes");
_Static_assert(offsetof(struct _posix_spawnattr, psa_launch_type) == B2L_SPAWNATTR27_TAIL, "psa_launch_type");
_Static_assert(offsetof(struct _posix_spawnattr, psa_sec_flags) == 170, "psa_sec_flags");
_Static_assert(offsetof(struct _posix_spawnattr, psa_kqworkloop_soft_limit) == 180, "psa_kqworkloop_soft_limit");
_Static_assert(offsetof(struct _posix_spawnattr, psa_ports) == 192, "psa_ports");

static void
b2l_spawnattr27_apply(const struct b2l_spawnattr27_tail *tail, struct _posix_spawnattr *attr)
{
	attr->psa_launch_type = tail->launch_type;
	attr->psa_sec_flags = (uint16_t)(tail->sec_flags & B2L_SPAWNATTR27_SEC_FLAGS);
	attr->psa_crash_count = tail->crash_count;
	attr->psa_throttle_timeout = tail->throttle_timeout;
	attr->psa_kqworkloop_soft_limit = tail->kqworkloop_soft_limit;
	attr->psa_kqworkloop_hard_limit = tail->kqworkloop_hard_limit;
	attr->psa_conclave_mem_limit = tail->conclave_mem_limit;
}

/* After the plain copyin of the part before the pointers: put the moved fields
 * where this kernel looks for them. Any other size is left as it was read. */
static int
b2l_spawnattr27_fix(user_addr_t attrp, size_t size, struct _posix_spawnattr *attr)
{
	static unsigned seen;
	struct b2l_spawnattr27_tail tail;
	if (size != B2L_SPAWNATTR27_SIZE) return 0;
	int error = copyin(attrp + B2L_SPAWNATTR27_TAIL, &tail, sizeof(tail));
	if (error) return error;
	const unsigned wrong = attr->psa_kqworkloop_hard_limit;
	b2l_spawnattr27_apply(&tail, attr);
	if (__atomic_fetch_add(&seen, 1, __ATOMIC_RELAXED) < 4) {
		b2l_early_trace("B2L SPAWN27: 256-byte attributes: sec=0x%x sanitizers=%u throttle=%u kqworkloops=%u/%u (read as %u before)\n",
		    tail.sec_flags, tail.sanitizers, tail.throttle_timeout, tail.kqworkloop_soft_limit,
		    tail.kqworkloop_hard_limit, wrong);
	}
	return 0;
}
#endif
