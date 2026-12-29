package top.ozaoza.remoe.signaling

internal fun isManagedConnectionReplacement(code: Int, reason: String): Boolean =
    code == 4001 && reason == "Replaced by a newer connection"
