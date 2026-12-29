package top.ozaoza.remoe.protocol

/**
 * Host → Client: how a remote unlock attempt is going (Host 0.8.21+).
 *
 * Carried in a [RemoteUnlockStateHeader] binary message (magic `ULRS`). Kept as its own enum rather
 * than reusing [InputType] because the values are *states*, not requests — a state can be reported
 * many times per attempt and never causes an action.
 */
enum class RemoteUnlockState(val wireValue: Int) {
    IDLE(0),
    STARTING(1),
    AWAITING_SESSION(2),
    HANDING_BACK(3),
    RESTORING(4),
    DONE(5),
    FAILED(6),

    ;

    companion object {
        fun fromWire(value: Int): RemoteUnlockState =
            entries.firstOrNull { it.wireValue == value } ?: IDLE
    }
}

/**
 * Why an attempt failed, so the client can say something specific.
 *
 * ★ The `wireValue` is what the Host sends; the `DETAIL_*` names exist on the enum itself so
 *   `when` expressions in the UI read naturally. They are properties, not separate constants, so
 *   there is exactly one list to keep in sync with the Host's `RemoteUnlockDetail`.
 */
enum class RemoteUnlockDetail(val wireValue: Int) {
    NONE(0),
    NO_CREDENTIAL(1),
    STORED_CREDENTIAL_BAD(2),
    CREDENTIAL_REJECTED(3),
    RDP_DISABLED(4),
    RDP_LAUNCH_FAILED(5),
    RDP_SESSION_TIMEOUT(6),
    TSCON_FAILED(7),
    ALREADY_RUNNING(8),
    NOT_LOCKED(9),
    SESSION_BUSY(10),

    ;

    companion object {
        fun fromWire(value: Int): RemoteUnlockDetail =
            entries.firstOrNull { it.wireValue == value } ?: NONE
    }
}

/**
 * The `ULRS` message: one unlock progress report.
 *
 * Wire shape (little endian, 20 bytes):
 * ```
 *   u32 magic   = 0x53524c55  ("ULRS")
 *   u16 version
 *   u16 headerSize
 *   u16 state
 *   u16 detail
 *   u16 reserved
 *   u32 sequence
 * ```
 */
data class RemoteUnlockStateReport(
    val state: RemoteUnlockState,
    val detail: RemoteUnlockDetail,
    val sequence: Int = 0,
)

object RemoteUnlockStateCodec {
    /** Same value as [Protocol.REMOTE_UNLOCK_STATE_MAGIC]; kept here as the one used by the codec. */
    const val MAGIC = 0x53524c55
    const val SIZE = 20

    fun decode(bytes: ByteArray): RemoteUnlockStateReport {
        requireExactSize(bytes, SIZE, "RemoteUnlockState")
        val buffer = bytes.littleEndianView()
        val magic = buffer.int
        if (magic != MAGIC) throw ProtocolException("bad unlock state magic")
        buffer.getUnsignedShortValue()                 // version
        val headerSize = buffer.getUnsignedShortValue()
        if (headerSize != SIZE) throw ProtocolException("bad unlock state header size")
        val state = RemoteUnlockState.fromWire(buffer.getUnsignedShortValue())
        val detail = RemoteUnlockDetail.fromWire(buffer.getUnsignedShortValue())
        buffer.getUnsignedShortValue()                 // reserved
        val sequence = buffer.getUnsignedIntValue().toInt()
        return RemoteUnlockStateReport(state, detail, sequence)
    }
}
