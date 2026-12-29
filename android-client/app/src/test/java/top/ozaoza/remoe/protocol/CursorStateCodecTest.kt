package top.ozaoza.remoe.protocol

import org.junit.Assert.assertEquals
import org.junit.Assert.assertNull
import org.junit.Assert.assertThrows
import org.junit.Test

class CursorStateCodecTest {
    @Test fun `cursor report uses little endian coordinates and unsigned sequence`() {
        assertEquals(CursorState(65_535, 0, true, false, true, UInt.MAX_VALUE),
            CursorStateCodec.decodeOrNull(packet(flags = 5)))
        assertEquals(CursorState(65_535, 0, false, true, false, UInt.MAX_VALUE),
            CursorStateCodec.decodeOrNull(packet(flags = 2)))
    }

    @Test fun `malformed optional report is ignored`() {
        assertNull(CursorStateCodec.decodeOrNull(packet().copyOf(23)))
        assertNull(CursorStateCodec.decodeOrNull(packet().copyOf(25)))
        assertNull(CursorStateCodec.decodeOrNull(packet(magic = 0)))
        assertNull(CursorStateCodec.decodeOrNull(packet(version = Protocol.VERSION + 1)))
        assertNull(CursorStateCodec.decodeOrNull(packet(headerSize = 20)))
        assertNull(CursorStateCodec.decodeOrNull(packet(flags = 8)))
        assertNull(CursorStateCodec.decodeOrNull(packet(x = 65_536)))
        assertNull(CursorStateCodec.decodeOrNull(packet(y = -1)))
    }

    @Test fun `client settings carry the cursor bit alongside other flags`() {
        val config = ClientConfig(flags = Protocol.CLIENT_FLAG_TEXT_INPUT or Protocol.CLIENT_FLAG_CURSOR_STATE)
        assertEquals(24, ClientConfigCodec.decode(ClientConfigCodec.encode(config)).flags)
    }

    @Test fun `cursor refresh is input type twelve with zero parameters`() {
        val event = RemoteInputEvent(InputType.REQUEST_CURSOR_STATE)
        val bytes = InputEventCodec.encode(event)
        assertEquals(12, bytes[8].toInt())
        assertEquals(event, InputEventCodec.decode(bytes))
        for (invalid in listOf(event.copy(flags = 1), event.copy(value1 = 1), event.copy(value2 = 1))) {
            assertThrows(ProtocolException::class.java) { InputEventCodec.encode(invalid) }
        }
    }

    private fun packet(magic: Int = 0x53525543, version: Int = Protocol.VERSION, headerSize: Int = 24,
                       flags: Int = 5, x: Int = 65_535, y: Int = 0) = littleEndianBuffer(24).apply {
        putInt(magic)
        putShort(version.toShort())
        putShort(headerSize.toShort())
        putInt(flags)
        putInt(x)
        putInt(y)
        putInt(-1)
    }.array()
}
