package top.ozaoza.remoe.input

import android.app.Activity
import android.app.Application
import android.view.KeyEvent
import android.view.View
import android.view.ViewGroup
import android.widget.Button
import android.widget.FrameLayout
import android.widget.ScrollView
import org.junit.After
import org.junit.Assert.*
import org.junit.Before
import org.junit.Test
import org.junit.runner.RunWith
import org.robolectric.Robolectric
import org.robolectric.RobolectricTestRunner
import org.robolectric.annotation.Config
import top.ozaoza.remoe.protocol.RemoteInputEvent
import top.ozaoza.remoe.settings.KeyPanelSettings
import top.ozaoza.remoe.settings.KeyPanelSize

@RunWith(RobolectricTestRunner::class)
@Config(sdk = [35], application = Application::class)
class RemoteKeyPanelsViewTest {
    private val activityController = Robolectric.buildActivity(Activity::class.java)
    private val events = mutableListOf<RemoteInputEvent>()
    private val keyboard = RemoteKeyboardController { events.add(it) }
    private lateinit var host: FrameLayout
    private lateinit var panels: RemoteKeyPanels
    private var closeRequests = 0

    @Before
    fun setUp() {
        val activity = activityController.setup().visible().get()
        host = FrameLayout(activity)
        panels = RemoteKeyPanels(activity, keyboard) { closeRequests++; panels.hidePanels() }
        host.addView(panels, FrameLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT))
        activity.setContentView(host)
    }

    @After
    fun tearDown() { activityController.pause().stop().destroy() }

    @Test
    fun closeNotifiesOnceWhereExternalHideAndPanelSwitchOnlyReleasePanelInput() {
        assertFalse(panels.active)
        assertEquals(View.GONE, panels.visibility)
        panels.showKeyboard()
        assertTrue(panels.active)
        panels.descendants().filterIsInstance<Button>().first { it.contentDescription == "右 Shift" }.performClick()
        assertTrue(keyboard.isPressed(KeyEvent.KEYCODE_SHIFT_RIGHT))
        panels.showShortcuts()
        assertTrue(panels.active)
        assertFalse(keyboard.isPressed(KeyEvent.KEYCODE_SHIFT_RIGHT))
        assertEquals(listOf(0, 1), events.map { it.flags })
        panels.descendants().filterIsInstance<Button>().first { it.text == "关闭" }.performClick()
        assertFalse(panels.active)
        assertEquals(1, closeRequests)
        panels.showKeyboard()
        panels.hidePanels()
        assertEquals(1, closeRequests)
    }

    @Test
    fun measuredPanelRespectsTheWindowCapAndExcessKeyboardRowsRemainScrollable() {
        val activity = activityController.get()
        KeyPanelSettings(activity).saveSize(true, KeyPanelSize(scale = 200, height = 30))
        panels.showKeyboard()
        val frame = android.graphics.Rect().also(panels::getWindowVisibleDisplayFrame)
        val height = frame.height().takeIf { it > 0 } ?: activity.resources.displayMetrics.heightPixels
        panels.measure(View.MeasureSpec.makeMeasureSpec(480, View.MeasureSpec.EXACTLY),
            View.MeasureSpec.makeMeasureSpec(height, View.MeasureSpec.AT_MOST))
        panels.layout(0, 0, panels.measuredWidth, panels.measuredHeight)
        assertTrue(panels.measuredHeight > 0)
        assertTrue(panels.measuredHeight <= height * 30 / 100)
        val scroll = panels.descendants().filterIsInstance<ScrollView>().single()
        assertTrue(scroll.getChildAt(0).height > scroll.height)
    }

    @Test
    fun preferencesKeepIndependentSizesAndDoNotRestoreAnIntentionallyEmptyShortcutList() {
        val context = activityController.get()
        KeyPanelSettings(context).apply {
            saveSize(true, KeyPanelSize(scale = 130, height = 38))
            saveSize(false, KeyPanelSize(scale = 80))
            saveShortcuts(emptyList())
        }
        KeyPanelSettings(context).apply {
            assertEquals(KeyPanelSize(scale = 130, height = 38), loadSize(true))
            assertEquals(KeyPanelSize(scale = 80), loadSize(false))
            assertTrue(loadShortcuts().isEmpty())
            resetShortcuts()
            saveSize(true, KeyPanelSize())
            assertEquals(RemotePanelKeys.defaults, loadShortcuts())
            assertEquals(KeyPanelSize(), loadSize(true))
        }
    }

    private fun View.descendants(): Sequence<View> = sequence {
        yield(this@descendants)
        if (this@descendants is ViewGroup) for (index in 0 until childCount) yieldAll(getChildAt(index).descendants())
    }
}
