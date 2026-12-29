package top.ozaoza.remoe.protocol

import org.junit.Assert.assertArrayEquals
import org.junit.Assert.assertEquals
import org.junit.Assert.fail
import org.junit.Test
import top.ozaoza.remoe.rtc.PairedWire

class ClipboardControlVersionTest {
    @Test
    fun clipUsesExactlyOneVersionConversionAtTheControlBoundary() {
        val clipboard = ClipboardText("  中文\r\n🌱  ", UInt.MAX_VALUE)
        val v11 = ClipboardCodec.encode(clipboard)
        val legacy = PairedWire.prepareConfig(ClientConfig(), PairedWire.Answer.LEGACY).session
        val paired = PairedWire.prepareConfig(ClientConfig(), PairedWire.Answer.PAIRED).session
        val expectedV12 = v11.copyOf().apply { this[4] = PairedWire.PAIRED_VERSION.toByte() }

        assertEquals(Protocol.CLIPBOARD_MAGIC, legacy.normalizeInboundControl(legacy.encodeControl(v11)))
        assertEquals(clipboard, ClipboardCodec.decode(v11))
        val outbound = paired.encodeControl(v11)
        assertArrayEquals(expectedV12, outbound)
        rejects { legacy.normalizeInboundControl(outbound) }
        rejects { paired.normalizeInboundControl(v11) }
        rejects { paired.encodeControl(outbound) }
        rejects { ClipboardCodec.decode(outbound) }

        assertEquals(Protocol.CLIPBOARD_MAGIC, paired.normalizeInboundControl(outbound))
        assertArrayEquals(v11, outbound)
        assertEquals(clipboard, ClipboardCodec.decode(outbound))
        rejects { paired.normalizeInboundControl(outbound) }
    }

    private fun rejects(block: () -> Unit) {
        try {
            block()
            fail("Expected a ProtocolException")
        } catch (_: ProtocolException) {
            // Version mismatches are rejected rather than sent to the payload decoder.
        }
    }
}
