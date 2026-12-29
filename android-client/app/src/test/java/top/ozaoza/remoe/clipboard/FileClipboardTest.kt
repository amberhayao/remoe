package top.ozaoza.remoe.clipboard

import java.io.ByteArrayOutputStream
import java.io.InputStream
import java.nio.ByteBuffer
import java.nio.ByteOrder
import java.util.concurrent.CountDownLatch
import java.util.concurrent.Executors
import java.util.concurrent.TimeUnit
import java.util.concurrent.atomic.AtomicBoolean
import org.junit.Assert.assertArrayEquals
import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertNotNull
import org.junit.Assert.assertNull
import org.junit.Assert.assertTrue
import org.junit.Test
import top.ozaoza.remoe.clipboard.FileClipboardCodec.Frame

class FileClipboardTest {
    @Test fun beginMatchesPackedCppHeaderAndUsesIndependentVersion() {
        val golden = "46 43 4c 50 01 00 24 00 01 00 00 00 ef cd ab 89" +
            " 02 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 05 00 00 00 61 2e 74 78 74"
        val bytes = golden.split(" ").map { it.toInt(16).toByte() }.toByteArray()
        val frame = checkNotNull(FileClipboardCodec.decode(bytes))
        assertEquals(0x89abcdef.toInt(), frame.id)
        assertEquals(2L, frame.size)
        assertEquals("a.txt", FileClipboardCodec.decodeName(frame.payload))
        assertArrayEquals(bytes, FileClipboardCodec.encode(frame))
    }

    @Test fun rejectsInvalidLengthsOffsetsAndUnsafeNames() = with(FileClipboardCodec) {
        val valid = encode(Frame(DATA, 1, 2, 0, byteArrayOf(1, 2)))
        assertNull(decode(valid.copyOf(valid.size - 1)))
        assertNull(decode(valid.copyOf(valid.size + 1)))
        for ((index, value) in listOf(4 to 11, 12 to 0, 16 to -1, 16 to (MAX_FILE + 1).toInt(), 24 to 1, 32 to -1)) {
            val bad = valid.copyOf()
            ByteBuffer.wrap(bad).order(ByteOrder.LITTLE_ENDIAN).putInt(index, value)
            assertNull("Invalid field at offset $index", decode(bad))
        }
        for (name in listOf("../a", "/tmp/a", "C:\\x", "name.", "name ", "NUL.txt", "COM¹.bin",
            "LPT0.txt", "conout$", "a\u0000b", "a\u007fb", "🌱".repeat(61), "\ud800")) {
            assertNull(name, encodeName(name))
        }
        assertNotNull(encodeName("🌱".repeat(60)))
        assertNull(decodeName(byteArrayOf(0xc0.toByte(), 0x80.toByte())))
    }

    @Test fun onlyCompleteInOrderFileCanBeTakenAndStaleOfferDoesNotMatch() = with(FileClipboardCodec) {
        val inbox = FileClipboardInbox(::MemoryStage)
        val name = checkNotNull(encodeName("数据.bin"))
        inbox.receive(Frame(BEGIN, 1, 2, 0, name))
        inbox.receive(Frame(DATA, 1, 2, 1, byteArrayOf(2)))
        inbox.receive(Frame(END, 1, 2, 2))
        assertNull(inbox.pending)
        inbox.receive(Frame(BEGIN, 1, 2, 0, name))
        inbox.receive(Frame(DATA, 1, 2, 0, byteArrayOf(1, 2)))
        inbox.receive(Frame(CANCEL, 2, 2, 2))
        assertNull(inbox.pending)
        inbox.receive(Frame(END, 1, 2, 2))
        val old = checkNotNull(inbox.pending)
        inbox.receive(Frame(BEGIN, 1, 2, 0, name))
        inbox.receive(Frame(DATA, 1, 2, 0, byteArrayOf(3, 4)))
        inbox.receive(Frame(END, 1, 2, 2))
        assertNull(inbox.take(old))
        val offer = checkNotNull(inbox.pending)
        val stage = checkNotNull(inbox.take(offer))
        stage.use { assertArrayEquals(byteArrayOf(3, 4), it.open().readBytes()) }
        assertNull(inbox.pending)
    }

    @Test fun outgoingHandlesNoBytesAndRejectsProviderSizeChanges() = with(FileClipboardCodec) {
        val frames = mutableListOf<Frame>()
        fun send(actual: ByteArray, size: Long) = sendClipboardFile(1, "a", size, { actual.inputStream() }, { true }) { packet, _ ->
            frames += checkNotNull(decode(packet))
            FilePacketResult.SENT
        }
        assertTrue(send(byteArrayOf(), 0))
        assertEquals(listOf(BEGIN, END), frames.map { it.kind })
        frames.clear()
        assertFalse(send(byteArrayOf(), 1))
        assertEquals(listOf(BEGIN, CANCEL), frames.map { it.kind })
        frames.clear()
        assertFalse(send(byteArrayOf(1, 2), 1))
        assertEquals(listOf(BEGIN, DATA, CANCEL), frames.map { it.kind })
        assertEquals(1L, frames.last().offset)
    }

    @Test fun quotaAppliesAcrossCancelledFilesWithoutAllocatingFileSize() = with(FileClipboardCodec) {
        var stages = 0
        val inbox = FileClipboardInbox { stages++; MemoryStage() }
        repeat(5) { index ->
            inbox.receive(Frame(BEGIN, index + 1, MAX_FILE, 0, byteArrayOf(65)))
            inbox.receive(Frame(CANCEL, index + 1, MAX_FILE, 0))
        }
        assertEquals(4, stages)
        assertNull(inbox.pending)
    }

    @Test fun cancelledSendDoesNotFinishAndDoesNotCancelConcurrentReceive() = with(FileClipboardCodec) {
        val readEntered = CountDownLatch(1)
        val releaseRead = CountDownLatch(1)
        val closed = AtomicBoolean()
        val active = AtomicBoolean(true)
        val frames = mutableListOf<Frame>()
        val worker = Executors.newSingleThreadExecutor()
        val source = object : InputStream() {
            override fun read(): Int = error("Unexpected single-byte read")
            override fun read(b: ByteArray, off: Int, len: Int): Int {
                readEntered.countDown()
                check(releaseRead.await(5, TimeUnit.SECONDS))
                b[off] = 42
                return 1
            }
            override fun close() { closed.set(true) }
        }
        try {
            val result = worker.submit<Boolean> {
                sendClipboardFile(7, "out", 1, { source }, active::get) { packet, writing ->
                    if (!writing()) FilePacketResult.CLOSED else {
                        frames += checkNotNull(decode(packet))
                        FilePacketResult.SENT
                    }
                }
            }
            assertTrue(readEntered.await(5, TimeUnit.SECONDS))
            val inbox = FileClipboardInbox(::MemoryStage)
            inbox.receive(Frame(BEGIN, 7, 1, 0, byteArrayOf(65)))
            active.set(false)
            inbox.receive(Frame(DATA, 7, 1, 0, byteArrayOf(3)))
            inbox.receive(Frame(END, 7, 1, 1))
            releaseRead.countDown()
            assertFalse(result.get(5, TimeUnit.SECONDS))
            assertTrue(closed.get())
            assertEquals(listOf(BEGIN, CANCEL), frames.map { it.kind })
            assertEquals(7, inbox.pending?.id)
            inbox.clear()
        } finally {
            releaseRead.countDown()
            worker.shutdownNow()
        }
    }

    private class MemoryStage : FileClipboardInbox.Stage {
        private val data = ByteArrayOutputStream()
        override fun append(bytes: ByteArray) = data.write(bytes)
        override fun open() = data.toByteArray().inputStream()
        override fun finish() = Unit
        override fun close() = Unit
    }
}
