/* SPDX-License-Identifier: BSD-2-Clause */
/*
 * B2L (round 134): the network rules of iOS 27 on a kernel of iOS 26's generation.
 *
 * Boot 134, the fourth try with a car. The phone joined the car's network, took an address, saw the car's
 * service -- and the car never called back, because nothing the phone's own resolver sent to the local network
 * left the phone: every multicast packet of Bonjour, the router solicitations of IPv6, the first queries to the
 * router's own DNS, at home as in the car, were refused with "no route to host", and the kernel told the system
 * that the local network was denied to its own daemons.
 *
 * The rules are the ones of Local Network privacy, and iOS 27 writes them differently from iOS 26. The daemon
 * that installs them (seen in both systems' own programs) makes, for the default of every program that has no
 * rule of its own, one rule whose only test besides "any interface" is the program's signing identifier, with a
 * placeholder for the identifier that is no program's; what it says is "go to the rules that deny the local
 * network". Next come the rule that lets every platform binary pass and the one that sends the user's apps to
 * the deny rules. iOS 26's daemon makes no rule with a signing identifier alone. XNU 12377 looks at a rule's
 * signing identifier only inside its test of the application the rule names; in a rule that names none the
 * identifier is never looked at, so the placeholder's rule matched every program and sent the system's own
 * daemons to the deny rules before the rule that lets them pass. The kernel iOS 27 is written for has to compare
 * the identifier by itself (its source is not published); here it does, for a rule that names no application,
 * with the comparison XNU already makes. Two rules that name different identifiers are also told apart when the
 * kernel throws out rules an earlier one makes useless: XNU compares everything else there, and without this a
 * program's own rule was hidden by the placeholder's.
 *
 * The decisions are here, as numbers, so that they can be run on a host; the patch (0083) gives them the
 * rule's own fields.
 */
#ifndef B2L_NECP_RULES_H
#define B2L_NECP_RULES_H

/* The rule tests the signing identifier and names no application: XNU's own test never comes to it. */
static inline int
b2l_necp_signing_is_alone(int rule_names_application, int rule_names_signing_identifier)
{
	return !rule_names_application && rule_names_signing_identifier;
}

/*
 * Such a rule and a program: 1 when the rule can still be the program's. same: the program's signing identifier
 * is the rule's (0 as well when the program has none). negated: the rule says "any identifier but this one".
 */
static inline int
b2l_necp_signing_matches(int negated, int same)
{
	return negated ? !same : (same != 0);
}

/* A line for the log is said the first `most` times: 1 while there are lines left. */
static inline int
b2l_necp_say(unsigned int said, unsigned int most)
{
	return said < most;
}

#endif /* B2L_NECP_RULES_H */
