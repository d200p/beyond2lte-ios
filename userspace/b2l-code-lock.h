// SPDX-License-Identifier: BSD-2-Clause
/*
 * Round 177: two things of SpringBoard's that a phone with an unlock code needs (docs/passcode.md). With none set neither does
 * anything that is seen.
 *
 * Who counts the wrong codes. iOS has two ways: a phone with a Secure Enclave asks the key store, one without keeps a count of its
 * own in SpringBoard's settings, says "iPhone unavailable" for good at the eleventh and, if the owner has asked for "Erase Data",
 * wipes the phone at the tenth. This phone says that it has no Secure Enclave, so it would get the second; but its key store
 * counts, with the waits, over restarts, and never for good. SpringBoard's controller is given the first way's object instead.
 *
 * Locked is locked. Once a code was entered SpringBoard takes the owner to be there until it takes that back itself, whatever the
 * key store says; if it does not (Scion saw it on a Galaxy S20), the lock screen opens without a code after the display was off.
 * So a second after the display went off with the lock screen up it is asked to, and three seconds later it is told to.
 *
 * b2l_code=0 in the boot arguments leaves both out, with the rest of it.
 */
#ifndef B2L_CODE_LOCK_H
#define B2L_CODE_LOCK_H
#include <notify.h>

#define CODE_ASK(t, object, name) ((t)class_getMethodImplementation(object_getClass(object), sel_registerName(name)))

typedef id (*code_id_fn)(id self, SEL cmd);
typedef id (*code_with_fn)(id self, SEL cmd, id with);
typedef void (*code_void_fn)(id self, SEL cmd);
typedef void (*code_give_fn)(id self, SEL cmd, const void *what);
typedef bool (*code_bool_fn)(id self, SEL cmd);

static void (*code_model_original)(id self, SEL cmd, id model);
static id code_controller;                      /* SpringBoard's one, that is never let go of */
static int code_blank_token;
static unsigned code_said;

static bool
code_class_has(Class c, const char *name, const char *types)
{
	const Method m = c != Nil ? class_getInstanceMethod(c, sel_registerName(name)) : NULL;
	const char *is = m != NULL ? method_getTypeEncoding(m) : NULL;

	return is != NULL && strcmp(is, types) == 0;
}

static bool
code_has(id object, const char *name, const char *types)
{
	return object != NULL && code_class_has(object_getClass(object), name, types);
}

/* -[SBFUserAuthenticationController _setModel:] */
static void
code_set_model(id self, SEL cmd, id model)
{
	const Class with = objc_lookUpClass("SBFUserAuthenticationModelSEP");
	const Ivar bag = class_getInstanceVariable(object_getClass(self), "_keybag");
	id other = NULL;

	code_controller = self;
	if (model != NULL && bag != NULL && code_class_has(with, "initWithKeyBag:", "@24@0:8@16") &&
	    strcmp(class_getName(object_getClass(model)), "SBFUserAuthenticationModelJournaledDefaults") == 0) {
		other = CODE_ASK(code_id_fn, (id)with, "alloc")((id)with, sel_registerName("alloc"));
		other = other != NULL ? CODE_ASK(code_with_fn, other, "initWithKeyBag:")(other, sel_registerName("initWithKeyBag:"), object_getIvar(self, bag)) : NULL;
	}
	code_model_original(self, cmd, other != NULL ? other : model);
	if (other != NULL) {
		CODE_ASK(code_void_fn, other, "release")(other, sel_registerName("release"));   /* the controller keeps it */
	}
	console_line(other != NULL ? "B2L SB CODE: wrong codes and their waits are the key store's\n" :
	    "B2L SB CODE: wrong codes are counted by SpringBoard: its classes are not as known\n");
}

static bool
code_blank(void)
{
	uint64_t state = 0;

	return notify_get_state(code_blank_token, &state) == NOTIFY_STATUS_OK && state != 0;
}

/* The lock screen is up? What cannot be asked is not. */
static bool
code_lock_screen(void)
{
	const Class c = objc_lookUpClass("SBLockScreenManager");
	const char *const one = "sharedInstanceForMainDisplayIfExists";
	id manager = c != Nil && code_has((id)c, one, "@16@0:8") ? CODE_ASK(code_id_fn, (id)c, one)((id)c, sel_registerName(one)) : NULL;

	return code_has(manager, "isUILocked", "B16@0:8") && CODE_ASK(code_bool_fn, manager, "isUILocked")(manager, sel_registerName("isUILocked"));
}

/* On the main queue. FIRMLY: not asked, told. */
static void
code_look(void *firmly)
{
	const char *const revoke = firmly != NULL ? "revokeAuthenticationImmediatelyForPublicReason:" : "revokeAuthenticationImmediatelyIfNecessaryForPublicReason:";
	const id c = code_controller;

	if (!code_has(c, "hasPasscodeSet", "B16@0:8") || !code_has(c, "isAuthenticated", "B16@0:8") || !code_has(c, revoke, "v24@0:8@16") ||
	    !code_blank() || !CODE_ASK(code_bool_fn, c, "hasPasscodeSet")(c, sel_registerName("hasPasscodeSet")) || !code_lock_screen() ||
	    !CODE_ASK(code_bool_fn, c, "isAuthenticated")(c, sel_registerName("isAuthenticated"))) {
		return;
	}
	CODE_ASK(code_give_fn, c, revoke)(c, sel_registerName(revoke), CFSTR("the display is off"));
	if (code_said < 4) {
		code_said++;
		console_line(firmly != NULL ? "B2L SB CODE: the display is off and the phone was still open: locked, firmly\n" :
		    "B2L SB CODE: the display is off and the phone was still open: locked\n");
	}
}

static void
code_went_blank(void)
{
	if (code_blank()) {
		dispatch_after_f(dispatch_time(DISPATCH_TIME_NOW, 1000000000ll), dispatch_get_main_queue(), NULL, code_look);
		dispatch_after_f(dispatch_time(DISPATCH_TIME_NOW, 4000000000ll), dispatch_get_main_queue(), &code_controller, code_look);
	}
}

static void
code_install(const char *args)
{
	if (strcmp(getprogname(), "SpringBoard") != 0 || boot_number(args, "b2l_code", 1) == 0) {
		return;
	}
	const Class c = objc_lookUpClass("SBFUserAuthenticationController");
	const Method m = c != Nil ? class_getInstanceMethod(c, sel_registerName("_setModel:")) : NULL;

	if (!code_class_has(c, "_setModel:", "v24@0:8@16")) {
		console_line("B2L SB CODE: SpringBoard's controller of the code is not as known: left alone\n");
		return;
	}
	code_model_original = (void (*)(id, SEL, id))method_getImplementation(m);
	method_setImplementation(m, (IMP)code_set_model);
	/* what backboardd says when the display is off, with 1, and on again, with 0 */
	(void)notify_register_dispatch("com.apple.springboard.hasBlankedScreen", &code_blank_token, dispatch_get_main_queue(), ^(int token) {
		(void)token;
		code_went_blank();
	});
}
#endif
