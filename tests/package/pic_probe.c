/*
 * Builds the installed static library into a shared library. The link
 * fails when the library was built without position-independent code,
 * which is the condition this probe exists to catch.
 */
#include "openarena.h"

const char *openarena_pic_probe(void)
{
	return oa_status_string(OA_OK);
}
