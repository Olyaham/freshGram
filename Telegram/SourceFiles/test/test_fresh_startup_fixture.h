#pragma once

namespace Test {

// Debug/test-agent-only startup fixture hooks. They are inert unless the
// selected disposable work directory contains "testing" and the matching
// TDESKTOP_TEST_FRESH_STARTUP_FIXTURE value.
void PrepareFreshStartupAccountFixture();
void ObserveFreshStartupAccountAttach();
void PrepareFreshStartupDatabaseFixture();

} // namespace Test
