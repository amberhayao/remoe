package top.ozaoza.remoe.input

import android.app.Activity
import android.app.AlertDialog
import android.app.Application
import android.content.Context
import android.os.Looper
import android.os.SystemClock
import android.view.Gravity
import android.view.MotionEvent
import android.view.View
import android.view.ViewGroup
import android.view.WindowManager
import android.widget.Button
import android.widget.EditText
import android.widget.FrameLayout
import android.widget.ScrollView
import android.widget.HorizontalScrollView
import android.widget.RadioButton
import android.widget.CheckBox
import android.widget.SeekBar
import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertSame
import org.junit.Assert.assertTrue
import org.junit.Test
import org.junit.runner.RunWith
import org.robolectric.Robolectric
import org.robolectric.RobolectricTestRunner
import org.robolectric.Shadows.shadowOf
import org.robolectric.annotation.Config
import org.robolectric.shadows.ShadowAlertDialog
import java.util.concurrent.TimeUnit

@RunWith(RobolectricTestRunner::class)
@Config(sdk = [35], qualifiers = "mdpi", application = Application::class)
class RemoteToolbarTest {
    @Test
    fun callerStateNeverEchoesButTapAndIdleRequestTheExpectedState() = withToolbar { f ->
        assertTrue(f.menu.performClick())
        assertEquals(listOf(true), f.requests)
        f.toolbar.setExpanded(true)
        assertEquals(listOf(true), f.requests)
        assertEquals("调用者菜单", f.menu.contentDescription)
        shadowOf(Looper.getMainLooper()).idleFor(29, TimeUnit.SECONDS)
        assertEquals(listOf(true), f.requests)
        shadowOf(Looper.getMainLooper()).idleFor(1, TimeUnit.SECONDS)
        assertEquals(listOf(true, false), f.requests)
        f.toolbar.setExpanded(false)
        shadowOf(Looper.getMainLooper()).idleFor(30, TimeUnit.SECONDS)
        assertEquals(listOf(true, false), f.requests)
    }

    @Test
    fun shortPortraitAndLandscapeViewportsCanScrollToDisconnect() = withToolbar { f ->
        f.toolbar.setExpanded(true)
        val viewports = listOf(Triple(300, 600, 420), Triple(480, 280, 120))
        for ((w, h, keyboard) in viewports) {
            f.layout(w, h, keyboard, bottomMargin = 60)
            val scroll = f.toolbar.getChildAt(0) as ScrollView
            assertTrue(scroll.height > 0)
            assertTrue(scroll.canScrollVertically(1))
            val scrollBottom = f.toolbar.y + scroll.bottom
            assertTrue(scrollBottom <= h - keyboard - 60)
            val disconnect = f.actions.last()
            val maxScroll = disconnect.bottom - scroll.height
            assertTrue(maxScroll > 0)
            scroll.scrollTo(0, maxScroll)
            assertEquals(maxScroll, scroll.scrollY)
            assertFalse(scroll.canScrollVertically(1))
            val y = scrollBottom - minOf(disconnect.height, scroll.height) / 2f
            val x = f.toolbar.x + scroll.left + scroll.width / 2f
            f.tap(x, y)
            scroll.scrollTo(0, 0)
        }
        assertEquals(listOf("断开", "断开"), f.clicked)
    }

    @Test
    fun buttonGapAndSpaceBesideHandleReachTheRemoteSurface() = withToolbar { f ->
        f.toolbar.setExpanded(true)
        f.layout(300, 480)
        val scroll = f.toolbar.getChildAt(0) as ScrollView
        val gapX = f.toolbar.x + scroll.left + scroll.width / 2f
        val gapY = f.toolbar.y + scroll.top + f.actions.first().bottom + 2f
        val handleGapX = f.toolbar.x + 4f
        f.tap(gapX, gapY)
        f.tap(handleGapX, f.toolbar.y + 4f)
        assertEquals(2, f.remoteDowns)
        assertEquals(emptyList<String>(), f.clicked)
        assertEquals(emptyList<Boolean>(), f.requests)
    }

    @Test
    fun draggingSuppressesTapAndRemembersPositionOnRecreationAndRotation() = withToolbar { f ->
        f.layout(300, 480)
        val startX = f.toolbar.x + f.menu.left + 24f
        val startY = f.toolbar.y + f.menu.top + 24f
        f.stroke(startX, startY, startX - 204f, startY + 102f)
        f.layout(300, 480)
        assertEquals(36f, f.toolbar.x + f.menu.left, 0f)
        assertEquals(114f, f.toolbar.y + f.menu.top, 0f)
        assertTrue(f.requests.isEmpty())

        f.recreateToolbar()
        f.layout(480, 300)
        assertEquals(55f, f.toolbar.x + f.menu.left, 0f)
        assertEquals(69f, f.toolbar.y + f.menu.top, 0f)
    }

    @Test
    fun homeSettingsAreModalAndPersistSizeTimeoutAndOrder() = withToolbar { f ->
        f.toolbar.visibility = View.GONE
        val editor = EditText(f.activity)
        f.root.addView(editor, FrameLayout.LayoutParams(150, 48))
        assertTrue(editor.requestFocus())
        f.toolbar.showSettings()
        val dialog = ShadowAlertDialog.getLatestAlertDialog()
        assertTrue(dialog.isShowing)
        val flags = dialog.window!!.attributes.flags
        val passThroughFlags = WindowManager.LayoutParams.FLAG_NOT_FOCUSABLE or
            WindowManager.LayoutParams.FLAG_NOT_TOUCH_MODAL
        assertEquals(0, flags and passThroughFlags)
        val content = dialog.window!!.decorView
        findButton(content, "增大 按钮大小：48 dp").performClick()
        findButton(content, "减小 自动收起：30 秒").performClick()
        findButton(content, "上移 断开").performClick()
        dialog.getButton(AlertDialog.BUTTON_NEGATIVE).performClick()
        shadowOf(Looper.getMainLooper()).idle()
        assertFalse(dialog.isShowing)
        assertSame(editor, f.root.findFocus())
        assertTrue(f.requests.isEmpty())

        f.recreateToolbar()
        f.toolbar.setExpanded(true)
        f.layout(400, 480)
        assertEquals(56, f.menu.height)
        assertTrue(f.actions.last().top < f.actions[1].top)
        shadowOf(Looper.getMainLooper()).idleFor(10, TimeUnit.SECONDS)
        assertEquals(listOf(false), f.requests)
    }

    @Test
    fun compactDefaultsUseIndependentTimersAndKeepAccessibleIcons() = withToolbar(null) { f ->
        f.toolbar.setExpanded(true)
        f.layout(300, 480)
        assertEquals(38, f.menu.height)
        val action = f.actions.first()
        assertEquals(94, action.width)
        assertEquals("第一项", action.text.toString())
        assertTrue(action.compoundDrawables[0] is RemoteToolbarIcon)
        shadowOf(Looper.getMainLooper()).idleFor(4, TimeUnit.SECONDS)
        f.layout(300, 480)
        assertEquals(38, action.width)
        assertEquals("", action.text.toString())
        assertEquals("第一项", action.contentDescription.toString())
        assertTrue(action.compoundDrawables[0] is RemoteToolbarIcon)
        assertTrue(f.requests.isEmpty())
        shadowOf(Looper.getMainLooper()).idleFor(26, TimeUnit.SECONDS)
        assertEquals(listOf(false), f.requests)
    }

    @Test
    fun remoteTouchRetractsFiniteLabelsWithoutUnfoldingOrDelayingTheBar() = withToolbar(null) { f ->
        f.toolbar.setExpanded(true)
        f.layout(300, 480)
        shadowOf(Looper.getMainLooper()).idleFor(2, TimeUnit.SECONDS)
        f.tap(10f, 10f)
        assertEquals(1, f.remoteDowns)
        assertTrue(f.actions.all { it.text.isEmpty() && it.isShown })
        assertTrue(f.requests.isEmpty())
        shadowOf(Looper.getMainLooper()).idleFor(28, TimeUnit.SECONDS)
        assertEquals(listOf(false), f.requests)
    }

    @Test
    fun alwaysChoicesAreIndependentAndBothStillAllowManualCollapse() = withToolbar(null) { f ->
        f.toolbar.setExpanded(true)
        f.toolbar.showSettings()
        val dialog = ShadowAlertDialog.getLatestAlertDialog()
        val content = dialog.window!!.decorView
        val buttonsAlways = descendants(content).filterIsInstance<CheckBox>()
            .single { it.text.toString() == "按钮显示时间：一直显示" }
        buttonsAlways.performClick()
        assertTrue(buttonsAlways.isChecked)
        dialog.getButton(AlertDialog.BUTTON_NEGATIVE).performClick()
        shadowOf(Looper.getMainLooper()).idleFor(40, TimeUnit.SECONDS)
        assertTrue(f.actions.all { it.text.isEmpty() && it.isShown })
        assertTrue(f.requests.isEmpty())

        f.toolbar.showSettings()
        val second = ShadowAlertDialog.getLatestAlertDialog()
        val labelsAlways = descendants(second.window!!.decorView).filterIsInstance<CheckBox>()
            .single { it.text.toString() == "文字显示时间：一直显示" }
        labelsAlways.performClick()
        assertTrue(labelsAlways.isChecked)
        second.getButton(AlertDialog.BUTTON_NEGATIVE).performClick()
        f.layout(300, 480)
        f.tap(10f, 10f)
        shadowOf(Looper.getMainLooper()).idleFor(200, TimeUnit.SECONDS)
        assertTrue(f.actions.all { it.text.isNotEmpty() && it.isShown })
        assertTrue(f.requests.isEmpty())
        f.menu.performClick()
        assertEquals(listOf(false), f.requests)
    }

    @Test
    fun alwaysVisibleLabelsDoNotDisableTheButtonTimer() = withToolbar(null) { f ->
        f.toolbar.showSettings()
        val dialog = ShadowAlertDialog.getLatestAlertDialog()
        descendants(dialog.window!!.decorView).filterIsInstance<CheckBox>()
            .single { it.text.toString() == "文字显示时间：一直显示" }.performClick()
        dialog.getButton(AlertDialog.BUTTON_NEGATIVE).performClick()
        f.recreateToolbar()
        f.toolbar.setExpanded(true)
        f.layout(300, 480)
        f.tap(10f, 10f)
        shadowOf(Looper.getMainLooper()).idleFor(29, TimeUnit.SECONDS)
        assertTrue(f.actions.all { it.text.isNotEmpty() && it.isShown })
        assertTrue(f.requests.isEmpty())
        shadowOf(Looper.getMainLooper()).idleFor(1, TimeUnit.SECONDS)
        assertEquals(listOf(false), f.requests)
    }

    @Test
    fun horizontalModeScrollsToLastActionAndPassesGapsThroughAfterRotation() = withToolbar("HORIZONTAL") { f ->
        f.toolbar.setExpanded(true)
        for ((w, h) in listOf(210 to 500, 260 to 120)) {
            f.layout(w, h)
            val scroll = f.toolbar.getChildAt(0) as HorizontalScrollView
            assertTrue(f.menu.right < scroll.left)
            assertEquals(f.menu.top, scroll.top)
            assertTrue(f.toolbar.x + scroll.right <= w - 12)
            assertTrue(scroll.canScrollHorizontally(1))
            val first = f.actions.first()
            f.tap(f.toolbar.x + scroll.left + first.right + 2f, f.toolbar.y + scroll.top + 5f)
            // The remote down hides text and narrows each button; reopening restores it.
            f.toolbar.setExpanded(true)
            f.layout(w, h)
            val last = f.actions.last()
            scroll.scrollTo(last.right - scroll.width, 0)
            assertFalse(scroll.canScrollHorizontally(1))
            f.tap(f.toolbar.x + scroll.right - 10f, f.toolbar.y + scroll.top + 10f)
            scroll.scrollTo(0, 0)
        }
        assertEquals(2, f.remoteDowns)
        assertEquals(listOf("断开", "断开"), f.clicked)
    }

    @Test
    fun settingsPreserveAuthorChoicesAndRestoreCompactDefaults() = withToolbar("TEXT") { f ->
        f.toolbar.showSettings()
        val dialog = ShadowAlertDialog.getLatestAlertDialog()
        val content = dialog.window!!.decorView
        fun chooseMode(label: String) = descendants(content).filterIsInstance<RadioButton>()
            .single { it.text.toString() == label }.performClick()
        findButton(content, "增大 按钮大小：48 dp").performClick()
        assertTrue(chooseMode("横向图标（菜单在左）"))
        val sliders = descendants(content).filterIsInstance<SeekBar>().associate { it.contentDescription to it.max }
        assertEquals(mapOf("文字显示时间" to 10, "按钮显示时间" to 170, "按钮大小" to 100,
            "文字区宽度" to 86, "按钮栏长度" to 70), sliders)
        val compactOrder = findButton(content, "上移 断开")
        assertTrue(compactOrder.performClick())
        assertTrue(chooseMode("原工具栏（文字）"))
        assertTrue(findButton(content, "减小 按钮大小：56 dp").isEnabled)
        assertTrue(f.actions.all { it.compoundDrawables[0] == null && it.text.isNotEmpty() })
        assertTrue(chooseMode("横向图标（菜单在左）"))
        assertTrue(descendants(content).filterIsInstance<Button>().single { it.text == "恢复默认" }.performClick())
        assertTrue(descendants(content).filterIsInstance<RadioButton>().single { it.text == "竖向图标" }.isChecked)
        dialog.getButton(AlertDialog.BUTTON_NEGATIVE).performClick()
        f.recreateToolbar()
        f.toolbar.setExpanded(true)
        f.layout(300, 480)
        assertTrue(f.toolbar.getChildAt(0) is ScrollView)
        assertEquals(38, f.menu.height)
        assertTrue(f.actions[1].top < f.actions[2].top)
    }

    private fun findButton(root: View, description: String): Button =
        descendants(root).filterIsInstance<Button>().single { it.contentDescription == description }

    private fun descendants(view: View): Sequence<View> = sequence {
        yield(view)
        if (view is ViewGroup) for (i in 0 until view.childCount) yieldAll(descendants(view.getChildAt(i)))
    }

    private fun withToolbar(style: String? = "TEXT", test: (Fixture) -> Unit) {
        Robolectric.buildActivity(Activity::class.java).setup().use { controller -> test(Fixture(controller.get(), style)) }
    }

    private class Fixture(val activity: Activity, style: String?) {
        val requests = mutableListOf<Boolean>()
        val clicked = mutableListOf<String>()
        var remoteDowns = 0
        val root = FrameLayout(activity).apply {
            addView(View(activity).apply {
                setOnTouchListener { _, event ->
                    if (event.actionMasked == MotionEvent.ACTION_DOWN) {
                        remoteDowns++
                        toolbar.collapseLabelsNow()
                    }
                    true
                }
            }, FrameLayout.LayoutParams(-1, -1))
        }
        lateinit var menu: Button
        lateinit var actions: List<Button>
        lateinit var toolbar: RemoteToolbar

        init {
            activity.getSharedPreferences("remote_toolbar", Context.MODE_PRIVATE).edit().clear().apply {
                if (style != null) putString("style", style)
            }.commit()
            activity.setContentView(root)
            recreateToolbar()
        }

        fun recreateToolbar() {
            if (::toolbar.isInitialized) root.removeView(toolbar)
            menu = Button(activity).apply { contentDescription = "调用者菜单" }
            actions = listOf("第一项", "第二项", "断开").map { label ->
                Button(activity).apply {
                    text = label
                    setOnClickListener { clicked += label }
                }
            }
            val roles = listOf(ToolbarIcon.PERFORMANCE, ToolbarIcon.SCREEN_KEYBOARD, ToolbarIcon.DISCONNECT)
            toolbar = RemoteToolbar(activity, menu, actions.zip(roles) { button, role -> RemoteToolbar.Action(button, role) }) { requests += it }
            root.addView(toolbar, FrameLayout.LayoutParams(-2, -2, Gravity.TOP or Gravity.END).apply {
                setMargins(12, 12, 12, 12)
            })
        }

        fun layout(width: Int, height: Int, keyboard: Int = 0, bottomMargin: Int = 12) {
            root.setPadding(0, 0, 0, keyboard)
            toolbar.layoutParams = (toolbar.layoutParams as FrameLayout.LayoutParams).apply {
                this.bottomMargin = bottomMargin
            }
            root.measure(View.MeasureSpec.makeMeasureSpec(width, View.MeasureSpec.EXACTLY),
                View.MeasureSpec.makeMeasureSpec(height, View.MeasureSpec.EXACTLY))
            root.layout(0, 0, width, height)
        }

        fun tap(x: Float, y: Float) {
            val now = SystemClock.uptimeMillis()
            send(now, MotionEvent.ACTION_DOWN, x, y)
            send(now, MotionEvent.ACTION_UP, x, y)
            shadowOf(Looper.getMainLooper()).idle()
        }

        fun stroke(x: Float, y: Float, endX: Float, endY: Float) {
            val now = SystemClock.uptimeMillis()
            send(now, MotionEvent.ACTION_DOWN, x, y)
            send(now, MotionEvent.ACTION_MOVE, endX, endY)
            send(now, MotionEvent.ACTION_UP, endX, endY)
            shadowOf(Looper.getMainLooper()).idle()
        }

        private fun send(down: Long, action: Int, x: Float, y: Float) {
            val event = MotionEvent.obtain(down, SystemClock.uptimeMillis(), action, x, y, 0)
            root.dispatchTouchEvent(event)
            event.recycle()
        }
    }
}
