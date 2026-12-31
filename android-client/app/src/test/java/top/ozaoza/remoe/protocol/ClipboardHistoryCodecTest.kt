package top.ozaoza.remoe.protocol

import org.junit.Assert.assertEquals
import org.junit.Assert.assertTrue
import org.junit.Assert.fail
import org.junit.Test
import java.nio.ByteBuffer
import java.nio.ByteOrder

/**
 * Tests for the clipboard-history decoder.
 *
 * ## Why the decoder gets the attention
 *
 * The Host builds the message, but this client is the trust boundary for everything on the wire: a
 * forged `entry_count` or `text_size` must not make it read past the buffer, and a non-UTF-8 payload
 * must be rejected rather than turned into replacement characters. The Host's own encoder is covered
 * by `tests/clipboard_history_test.cpp`; this file pins what the phone accepts.
 *
 * The wire shape is deliberately spelled out here instead of built with a helper from production
 * code: a test that reuses the encoder cannot notice a layout mistake shared by both sides.
 */
class ClipboardHistoryCodecTest {

    private fun message(
        entries: List<Pair<String, Long>>,
        entryCountOverride: Int? = null,
        payloadSizeOverride: Int? = null,
        magic: Int = Protocol.CLIPBOARD_HISTORY_MAGIC,
        sequence: Int = 7,
    ): ByteArray {
        val encoded = entries.map { (text, timestamp) ->
            val bytes = text.toByteArray(Charsets.UTF_8)
            val buffer = ByteBuffer.allocate(4 + 8 + bytes.size).order(ByteOrder.LITTLE_ENDIAN)
            buffer.putInt(bytes.size)
            buffer.putLong(timestamp)
            buffer.put(bytes)
            buffer.array()
        }
        val payloadSize = encoded.sumOf { it.size }
        val payload = encoded.fold(ByteArray(0)) { acc, bytes -> acc + bytes }
        val header = ByteBuffer.allocate(Protocol.CLIPBOARD_HISTORY_HEADER_SIZE)
            .order(ByteOrder.LITTLE_ENDIAN)
        header.putInt(magic)
        header.putShort(Protocol.VERSION.toShort())
        header.putShort(Protocol.CLIPBOARD_HISTORY_HEADER_SIZE.toShort())
        header.putInt(payloadSizeOverride ?: payloadSize)
        header.putInt(entryCountOverride ?: entries.size)
        header.putInt(sequence)
        return header.array() + payload
    }

    @Test
    fun decodesEntriesNewestFirstAndKeepsTheirTimestamps() {
        val history = ClipboardHistoryCodec.decode(
            message(listOf("newest" to 1_700_000_000_000L, "older" to 1_699_000_000_000L)),
        )
        assertEquals(2, history.entries.size)
        assertEquals("newest", history.entries[0].text)
        assertEquals(1_700_000_000_000L, history.entries[0].timestampMs)
        assertEquals("older", history.entries[1].text)
        assertEquals(7u, history.sequence)
    }

    @Test
    fun decodesAnEmptyHistory() {
        val history = ClipboardHistoryCodec.decode(message(emptyList()))
        assertTrue(history.entries.isEmpty())
    }

    @Test
    fun decodesCjkAndEmojiAsUtf8() {
        val history = ClipboardHistoryCodec.decode(
            message(listOf("你好🙂" to 1L)),
        )
        assertEquals("你好🙂", history.entries.single().text)
    }

    @Test
    fun rejectsATruncatedHeader() {
        val bytes = message(listOf("a" to 1L))
        try {
            ClipboardHistoryCodec.decode(bytes.copyOf(8))
            fail("a truncated header must be rejected")
        } catch (expected: ProtocolException) {
            assertTrue(expected.message!!.contains("truncated"))
        }
    }

    @Test
    fun rejectsAForgedEntryCountThatCannotFitThePayload() {
        // 2 entries claimed, but only one entry's bytes are present. Without the pre-loop check the
        // decoder would try to read the second one out of the next allocation.
        val bytes = message(listOf("a" to 1L), entryCountOverride = 2)
        try {
            ClipboardHistoryCodec.decode(bytes)
            fail("a count larger than the payload must be rejected")
        } catch (expected: ProtocolException) {
            assertTrue(expected.message!!.contains("header"))
        }
    }

    @Test
    fun rejectsAnEntryWhoseTextSizeRunsPastThePayload() {
        val bytes = message(listOf("abc" to 1L))
        // Rewrite the entry's text_size (at offset header + 0) to a value past the end.
        val tampered = bytes.copyOf()
        ByteBuffer.wrap(tampered).order(ByteOrder.LITTLE_ENDIAN)
            .putInt(Protocol.CLIPBOARD_HISTORY_HEADER_SIZE, 999)
        try {
            ClipboardHistoryCodec.decode(tampered)
            fail("a text size past the payload must be rejected")
        } catch (expected: ProtocolException) {
            assertTrue(expected.message!!.contains("entry"))
        }
    }

    @Test
    fun rejectsInvalidUtf8() {
        val bytes = message(listOf("x" to 1L))
        // Replace the single payload byte with 0xFF, which is never valid UTF-8.
        val tampered = bytes.copyOf()
        tampered[tampered.lastIndex] = 0xFF.toByte()
        try {
            ClipboardHistoryCodec.decode(tampered)
            fail("invalid UTF-8 must be rejected")
        } catch (expected: ProtocolException) {
            assertTrue(expected.message!!.contains("UTF-8"))
        }
    }

    @Test
    fun rejectsATrailingByteAfterTheLastEntry() {
        val bytes = message(listOf("a" to 1L)) + byteArrayOf(0)
        try {
            ClipboardHistoryCodec.decode(bytes)
            fail("trailing bytes must be rejected")
        } catch (expected: ProtocolException) {
            assertTrue(expected.message!!.contains("payload size") ||
                expected.message!!.contains("header"))
        }
    }
}
