#pragma once

// Automatic tscon: when an RDP client logs on to a LOCKED machine, hand that session straight back
// to the physical console.
//
// WHY THIS EXISTS
// ---------------
// The unlock chain that works (verified on this machine 2026-10-25) is:
//
//   locked PC -> client connects over RDP -> NLA accepts the Microsoft account and lands on an
//   UNLOCKED desktop -> `tscon <rdpSession> /dest:console` moves that session to the physical
//   monitor, still unlocked -> RDP drops -> the real screen shows the desktop again.
//
// The middle step used to be a script the user ran by hand inside the RDP session
// (_unlock-to-console.bat). That is the one step worth automating: everything else is the user
// deciding to connect, which must stay manual.
//
// ★★★ THIS MODULE NEVER STARTS AN RDP CONNECTION. It only observes sessions and calls tscon.
//     Launching mstsc from the host is impossible (Windows refuses to let an RDP client connect to
//     the console session that runs it: "你正在运行一个控制台会话"), and that mistake is recorded in
//     remoe-RDP解锁-最终结论与内嵌方案.md so it is not repeated.
//
// SAFETY: it acts ONLY while the machine is locked. On an unlocked desktop an incoming RDP session
// is a normal remote-desktop session and moving it to the console would yank the picture away from
// the person using it.

namespace remoe {

// Runs forever on its own thread; stops when `stop_event` is signalled or the process exits.
//
// Checks every `kPollInterval` whether an RDP session appeared for a locked machine, and hands the
// first one back to the console exactly once per session id.
//
// Call with the handle the service uses for shutdown; pass a null handle to run until exit.
void run_auto_tscon_loop(void* stop_event);

}  // namespace remoe
