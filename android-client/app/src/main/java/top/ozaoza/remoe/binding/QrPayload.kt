package top.ozaoza.remoe.binding

/**
 * Picking a usable payload out of what a QR scan returns.
 *
 * A scan — from the camera or from a picture — can return several codes, and not all of them are
 * remoe invites. Both paths must apply *the same* rule for which one counts, or "it worked with the
 * camera but not with my screenshot" turns into a bug nobody can explain. Keeping the rule here also
 * makes it testable without a camera or a bitmap.
 */
object QrPayload {

    /**
     * The first raw value that [isUsable] accepts, or `null` when none of them do.
     *
     * Codes carrying no text at all (a format we did not ask for, a blank QR) are skipped rather than
     * treated as a failure — the next one may still be the invite.
     */
    fun firstUsable(rawValues: List<String?>, isUsable: (String) -> Boolean): String? =
        rawValues.firstNotNullOfOrNull { raw -> raw?.takeIf(isUsable) }
}
