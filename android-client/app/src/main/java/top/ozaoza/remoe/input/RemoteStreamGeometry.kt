package top.ozaoza.remoe.input

/** Geometry authority for one renderer/session. Accessed only from the Activity’s UI thread. */
internal class RemoteStreamGeometry {
    enum class HeaderChange { FIRST, DESKTOP_CHANGED, REPEATED, LEGACY_UPDATE }

    private var desktopIndependent: Boolean? = null
    private var headerWidth = 0
    private var headerHeight = 0

    // Until the first header says which mode was negotiated, a frame cannot define the desktop.
    val acceptsDecodedViewportSize: Boolean get() = desktopIndependent == false

    fun onHeader(width: Int, height: Int, independent: Boolean): HeaderChange {
        val result = when (desktopIndependent) {
            null -> HeaderChange.FIRST
            false -> HeaderChange.LEGACY_UPDATE
            true -> if (width != headerWidth || height != headerHeight) {
                HeaderChange.DESKTOP_CHANGED
            } else {
                HeaderChange.REPEATED
            }
        }
        if (result == HeaderChange.FIRST) desktopIndependent = independent
        headerWidth = width
        headerHeight = height
        return result
    }
}

internal enum class ViewportReplay { RESTORE, WAIT_FOR_LAYOUT, REFIT }

/** Replay only an exact desktop and phone box; an as-yet unmeasured box is not a mismatch. */
internal fun classifyViewportReplay(
    saved: ViewportTransform.ViewportState,
    desktopWidth: Int,
    desktopHeight: Int,
    boxWidth: Int,
    boxHeight: Int,
): ViewportReplay = when {
    desktopWidth != saved.contentWidth || desktopHeight != saved.contentHeight -> ViewportReplay.REFIT
    boxWidth <= 1 || boxHeight <= 1 -> ViewportReplay.WAIT_FOR_LAYOUT
    saved.matches(desktopWidth, desktopHeight, boxWidth, boxHeight) -> ViewportReplay.RESTORE
    else -> ViewportReplay.REFIT
}
