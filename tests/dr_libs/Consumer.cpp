#include <catch2/catch_test_macros.hpp>
#include <dr_wav.h>

TEST_CASE("dr_libs exposes a metadata-capable header to consumers")
{
#ifdef DRWAV_WITH_METADATA
  CHECK(DRWAV_WITH_METADATA != 0);
#else
  FAIL("selected dr_wav lacks DRWAV_WITH_METADATA");
#endif
}

TEST_CASE("dr_libs exposes length-delimited cue labels and ACID records")
{
  drwav_metadata record{};
  record.type = drwav_metadata_type_list_label;
  char label[]{'a', 'b'};
  record.data.labelOrNote = {7, sizeof(label), label};
  CHECK(record.data.labelOrNote.stringLength == 2);
  CHECK(record.data.labelOrNote.pString[1] == 'b');
  CHECK(sizeof(drwav_acid) == 24);
}
