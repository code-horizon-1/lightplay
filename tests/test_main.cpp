// Anchor translation unit for lightplay_core_tests.
//
// The suites live in per-suite STATIC libraries (see CMakeLists.txt) so
// each compiles as its own CI stage; main() itself is in
// test_audio_core.cpp, next to the real-file measurement mode it
// dispatches to. This file exists only so the executable target has a
// source of its own on every generator (Visual Studio included).
namespace lp_test {
extern const int kTestExecutableAnchor = 0;
} // namespace lp_test
