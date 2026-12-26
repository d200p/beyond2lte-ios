/* SPDX-License-Identifier: BSD-2-Clause */
/*
 * The MTLDataType of a function constant, from the name its shader's metadata gives the type ("bool", "uint4"):
 * a scalar's name and, for a vector, how many of them. 0 (MTLDataTypeNone) for what is neither (round 159).
 */
#ifndef B2L_CONSTANT_TYPE_H
#define B2L_CONSTANT_TYPE_H

#include <stddef.h>
#include <stdint.h>
#include <string.h>

static inline uint32_t
b2l_constant_type(const char *name)
{
	/* the scalar; the vectors of two, three and four are the three after it */
	static const struct {
		const char *name;
		uint32_t type;
	} scalars[] = {
		{ "bool", 53 }, { "char", 45 }, { "uchar", 49 }, { "short", 37 }, { "ushort", 41 }, { "int", 29 }, { "uint", 33 },
		{ "half", 16 }, { "float", 3 }, { "long", 81 }, { "ulong", 85 }, { "bfloat", 121 },
	};
	size_t length = name != NULL ? strlen(name) : 0;
	uint32_t more = 0;

	if (length > 1 && name[length - 1] >= '2' && name[length - 1] <= '4') {
		more = (uint32_t)(name[--length] - '1');
	}
	for (size_t i = 0; i < sizeof(scalars) / sizeof(scalars[0]); i++) {
		if (length == strlen(scalars[i].name) && memcmp(name, scalars[i].name, length) == 0) {
			return scalars[i].type + more;
		}
	}
	return 0;
}

#endif
