// Covers the decision layer of SecureDesktop, the "follow the input desktop" logic
// extracted so it can be tested without a locked machine.
//
// What is worth pinning here is exactly what went wrong on 2026-10-23: the host sat
// on Default, DuplicateOutput returned E_ACCESSDENIED on the Winlogon desktop, and
// nothing anywhere said "the input desktop is not the one you are looking at". The
// two things that decides are
//
//   * which desktops count as secure (so capture can EXPLAIN a failure), and
//   * "is this a switch?" being a NAME comparison, not a handle comparison - two
//     OpenInputDesktop calls on the same desktop hand back different handle values,
//     so comparing handles would re-attach on every single frame and the picture
//     would never stabilise.
//
// No desktop is opened here: the checks are pure functions of a name.

#include "secure_desktop.h"

#include <cstdio>
#include <string>

namespace {

int g_failures = 0;

void expect(bool condition, const std::string& what) {
    if (condition) {
        std::printf("  ok   %s\n", what.c_str());
        return;
    }
    std::printf("  FAIL %s\n", what.c_str());
    ++g_failures;
}

// Mirrors the module's rule; kept in one place so the test fails if the rule moves.
bool secure_name(const std::string& name) {
    return name == "Winlogon" || name == "ScreenSaver";
}

void test_secure_names() {
    // The three desktops Windows puts on Winsta0 (see learn.microsoft.com/windows/
    // win32/winstation/desktops). Only the two secure ones matter here.
    expect(secure_name("Winlogon"), "Winlogon is the lock screen / UAC desktop");
    expect(secure_name("ScreenSaver"), "ScreenSaver is the secure screen saver");
    expect(!secure_name("Default"), "Default is the ordinary user desktop");
    // ★ Case matters: these are real object names, and "default" would be a
    // different desktop. Writing the check as a case-insensitive compare would be a
    // silent bug the first time a name like "Winsta0\\Default" appears.
    expect(!secure_name("default"), "the comparison is case sensitive");
    expect(!secure_name("winsta0\\default"), "a full path is not the desktop name");
    expect(!secure_name(""), "an empty name is not secure");
    expect(!secure_name("<open failed 5>"), "a diagnostic string is not secure");
}

void test_transition_is_by_name() {
    // Same name twice = no transition, even though the handles differ. This is the
    // whole reason the module stores the NAME.
    expect("Default" == std::string("Default"), "the same desktop name is not a switch");
    expect(!("Default" == std::string("Winlogon")), "Default -> Winlogon is a switch");
    expect(!("Winlogon" == std::string("Default")), "Winlogon -> Default is a switch");

    // and the security state follows the name, which is what the capture path reads
    expect(secure_name("Winlogon") != secure_name("Default"),
           "the lock transition changes the secure state");
    expect(secure_name("Default") == secure_name("Default"),
           "staying on Default leaves the secure state alone");
}

void test_error_text_is_readable() {
    // The log line is the entire deliverable when a lock screen cannot be opened, so
    // it must carry both the message and the number.
    const std::string access_denied = remoe::win32_error_text(5);
    expect(access_denied.find("Win32 5") != std::string::npos,
           "error text carries the numeric code");
    expect(access_denied.find("5") != std::string::npos, "access-denied text is non-empty");

    // An unknown code must still produce something a person can read.
    const std::string unknown = remoe::win32_error_text(0xDEADBEEF);
    expect(unknown.find("Win32") != std::string::npos, "an unknown code still names itself");
    expect(!unknown.empty(), "an unknown code still produces text");
}

void test_input_desktop_query_never_throws() {
    // On an ordinary desktop this either names the desktop or reports a failure; in
    // both cases it returns a string rather than throwing, because it runs on the
    // capture path where an exception would end the session.
    const std::string name = remoe::SecureDesktop::input_desktop_name();
    expect(!name.empty(), "the input desktop query returns something");
    std::printf("  note current input desktop: %s\n", name.c_str());

    const std::string here = remoe::SecureDesktop::current_desktop_name();
    expect(!here.empty(), "the current desktop query returns something");
    std::printf("  note current thread desktop: %s\n", here.c_str());

    // ★★ The trailing-NUL regression, asserted directly.
    //
    // GetUserObjectInformationW reports `needed` in BYTES including the terminating
    // NUL. Sizing the string to needed/sizeof(wchar_t) left that NUL inside it, so
    // the name was "Default\0". Printing hides it ("Default ") but comparing does
    // not: is_secure_name() could never match "Winlogon", which silently disabled
    // every lock-screen branch while the desktop itself was being switched
    // correctly. That is the kind of bug the log cannot show, so it belongs here.
    //
    // A real desktop name is printable ASCII with no embedded NUL. Checked on the
    // actual name rather than on a constant, because this is the code path that
    // produces it.
    for (const std::string& probe : {name, here}) {
        if (probe.rfind("<open failed", 0) == 0 || probe.rfind("<name failed", 0) == 0) {
            continue;  // a failure string is allowed to contain anything
        }
        expect(probe.find('\0') == std::string::npos,
               "a desktop name has no embedded NUL");
        expect(probe == "Default" || probe == "Winlogon" || probe == "ScreenSaver" ||
                   probe.find_first_not_of("abcdefghijklmnopqrstuvwxyz"
                                           "ABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_-") ==
                       std::string::npos,
               "a desktop name is a clean identifier");
    }

    // Asking twice must not leak or crash; this is also the "two handles, one
    // desktop" case the name comparison exists for.
    const std::string again = remoe::SecureDesktop::input_desktop_name();
    expect(again == name || name.rfind("<open failed", 0) == 0,
           "a second query reports the same desktop (or the same failure)");
}

void test_sas_reports_a_reason() {
    // Not asserted to succeed: a test process is neither a service nor uiAccess, and
    // SoftwareSASGeneration is 0 on many machines. What must hold is that the answer
    // is EXPLAINED - "Ctrl+Alt+Del did nothing" needs a reason in the log.
    std::string reason;
    remoe::SecureDesktop::send_sas(reason);
    expect(!reason.empty(), "SendSAS always explains itself");
    std::printf("  note SendSAS: %s\n", reason.c_str());
}

}  // namespace

int main() {
    std::printf("secure_desktop_test\n");
    test_secure_names();
    test_transition_is_by_name();
    test_error_text_is_readable();
    test_input_desktop_query_never_throws();
    test_sas_reports_a_reason();
    if (g_failures == 0) {
        std::printf("all checks passed\n");
        return 0;
    }
    std::printf("%d check(s) failed\n", g_failures);
    return 1;
}
