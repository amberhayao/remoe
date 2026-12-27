package top.ozaoza.remoe.clipboard

import android.app.Activity
import android.app.AlertDialog
import android.content.ClipData
import android.content.ClipDescription
import android.content.ClipboardManager
import android.os.Looper
import android.os.PersistableBundle
import android.view.ViewGroup
import android.view.WindowManager
import android.widget.Button
import androidx.core.view.descendants
import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertTrue
import org.junit.Test
import org.junit.runner.RunWith
import org.robolectric.Robolectric
import org.robolectric.RobolectricTestRunner
import org.robolectric.Shadows.shadowOf
import org.robolectric.annotation.Config
import org.robolectric.shadows.ShadowAlertDialog

@RunWith(RobolectricTestRunner::class)
@Config(sdk = [35])
class ClipboardPanelTest {
    @Test
    fun phoneClipboardIsNotTouchedUntilButtonsArePressedAndPrivateTextNeverSends() {
        val activity = Robolectric.buildActivity(Activity::class.java).setup().get()
        val androidClipboard = activity.getSystemService(ClipboardManager::class.java)
        androidClipboard.setPrimaryClip(ClipData.newPlainText("before", "phone text"))
        val sent = mutableListOf<String>()
        val session = SessionClipboard().apply { markStreamReady() }
        val panel = ClipboardPanel(activity)
        panel.show(session) { sent += it; true }
        val dialog = ShadowAlertDialog.getLatestAlertDialog()
        assertTrue(dialog.window!!.attributes.flags and WindowManager.LayoutParams.FLAG_SECURE != 0)

        session.receive("remote text")
        panel.onClipboardChanged()
        shadowOf(Looper.getMainLooper()).idle()
        assertTrue(sent.isEmpty())
        assertEquals("phone text", androidClipboard.primaryClip?.getItemAt(0)?.text)
        dialog.button("发送手机剪贴板到电脑").performClick()
        assertEquals(listOf("phone text"), sent)

        androidClipboard.setPrimaryClip(ClipData.newPlainText("private", "not permitted").apply {
            description.extras = PersistableBundle().apply { putBoolean(ClipDescription.EXTRA_IS_SENSITIVE, true) }
        })
        dialog.button("发送手机剪贴板到电脑").performClick()
        assertEquals(listOf("phone text"), sent)

        androidClipboard.setPrimaryClip(ClipData.newRawUri("uri", android.net.Uri.parse("content://example/item")))
        dialog.button("发送手机剪贴板到电脑").performClick()
        assertEquals(listOf("phone text"), sent)

        dialog.button("复制到手机").performClick()
        val copied = androidClipboard.primaryClip!!
        assertEquals("remote text", copied.getItemAt(0).text)
        assertTrue(copied.description.extras!!.getBoolean(ClipDescription.EXTRA_IS_SENSITIVE))
        assertEquals(listOf("phone text"), sent)
        panel.dismiss()
    }

    @Test
    fun togglingHistoryAndDisconnectingNeverCopiesAnItemToPhone() {
        val activity = Robolectric.buildActivity(Activity::class.java).setup().get()
        val androidClipboard = activity.getSystemService(ClipboardManager::class.java)
        androidClipboard.setPrimaryClip(ClipData.newPlainText("before", "unchanged"))
        val session = SessionClipboard().apply { markStreamReady() }
        val panel = ClipboardPanel(activity)
        panel.show(session) { error("Unexpected outbound clipboard text") }
        val dialog = ShadowAlertDialog.getLatestAlertDialog()
        dialog.button("开启本次历史").performClick()
        assertTrue(session.snapshot().historyEnabled)
        session.receive("remembered text")
        panel.onClipboardChanged()
        shadowOf(Looper.getMainLooper()).idle()
        val oldCopy = dialog.button("复制到手机")
        dialog.button("关闭并清空本次历史").performClick()
        assertFalse(session.snapshot().historyEnabled)
        assertTrue(session.snapshot().items.isEmpty())
        oldCopy.performClick()
        session.close()
        panel.onClipboardChanged()
        shadowOf(Looper.getMainLooper()).idle()
        assertFalse(dialog.isShowing)
        assertEquals("unchanged", androidClipboard.primaryClip?.getItemAt(0)?.text)
    }

    private fun AlertDialog.button(label: String): Button =
        (window!!.decorView as ViewGroup).descendants.filterIsInstance<Button>()
            .single { it.text.toString() == label }
}
