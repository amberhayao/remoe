package top.ozaoza.remoe.unlock

import android.content.Context
import android.os.Build

/**
 * Best guess at the Windows account name to pre-fill in the unlock panel.
 *
 * ★ Why this exists at all: on a Windows machine signed in with a Microsoft account there are TWO
 *   names for the same person and they are not interchangeable —
 *     local name : amber
 *     Microsoft  : user@example.invalid     <- what actually authenticates
 *   RDP and LogonUser take the Microsoft form. Measured on the host machine 2026-10-25:
 *   `LogonUserW("amber", ".", <correct password>)` fails with 1326 because the local account has no
 *   usable password of its own (the credential lives in the cloud).
 *
 * ★ What the client can and cannot know: this app has no access to the Host's registry, so it
 *   cannot read the Microsoft e-mail the way the Host can. It only knows the account name that was
 *   recorded when this Host was paired, which is usually the same person. The field is editable
 *   precisely because the guess can be wrong.
 */
data class SuggestedAccount(
    /** What to put in the account field. May be empty when nothing was ever recorded. */
    val user: String,
    /** True when [user] looks like a Microsoft-account e-mail. Drives the hint text. */
    val microsoftAccount: Boolean,
)

/**
 * Reads the account recorded for the most recently used Host.
 *
 * Deliberately local-only: no network, no parsing of anything the Host sent, and no attempt to
 * derive a password (neither a password nor a PIN is recoverable from Windows, which is exactly why
 * the 2026-10-23 Credential Provider attempt failed).
 */
fun suggestWindowsAccount(context: Context): SuggestedAccount {
    val prefs = context.getSharedPreferences(PREFS_NAME, Context.MODE_PRIVATE)
    val stored = prefs.getString(KEY_LAST_ACCOUNT, "").orEmpty().trim()
    if (stored.isEmpty()) return SuggestedAccount("", false)
    return SuggestedAccount(stored, stored.contains('@'))
}

/** Remembers [user] so the next unlock panel opens with it already filled in. */
fun rememberWindowsAccount(context: Context, user: String) {
    val trimmed = user.trim()
    if (trimmed.isEmpty()) return
    context.getSharedPreferences(PREFS_NAME, Context.MODE_PRIVATE)
        .edit()
        .putString(KEY_LAST_ACCOUNT, trimmed)
        .apply()
}

private const val PREFS_NAME = "remoe.unlock"
private const val KEY_LAST_ACCOUNT = "last_account"

/**
 * The device model shown in the panel's hint. Not used for authentication — only to reassure the
 * user that the suggestion came from somewhere real rather than thin air.
 */
fun hostHintLine(): String = "${Build.MANUFACTURER} ${Build.MODEL}".trim()
