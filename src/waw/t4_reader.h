// BOZportable: a reader for World at War (T4) fastfiles: see t4_reader_body.h. t5_reader.h is the same reader over
// Black Ops' layouts (namespace t5), used to check the zones the converter writes.
#pragma once
#define T4_NS t4
#include "t4_reader_body.h"
#undef T4_NS
