package top.ozaoza.remoe

import android.app.AlertDialog
import android.content.Context
import android.os.Looper
import android.view.View
import android.view.ViewGroup
import android.widget.Button
import android.widget.CheckBox
import androidx.core.view.descendants
import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertTrue
import org.junit.Test
import org.junit.runner.RunWith
import org.robolectric.Robolectric
import org.robolectric.RobolectricTestRunner
import org.robolectric.RuntimeEnvironment
import org.robolectric.Shadows.shadowOf
import org.robolectric.annotation.Config
import org.robolectric.annotation.Implementation
import org.robolectric.annotation.Implements
import org.robolectric.shadows.ShadowAlertDialog
import top.ozaoza.remoe.auth.DeviceIdentityStore
import top.ozaoza.remoe.settings.RemoteControlSettings
import top.ozaoza.remoe.settings.RemoteOrientation

@RunWith(RobolectricTestRunner::class)
@Config(sdk = [35], shadows = [TouchModeMenuTest.NoDeviceIdentity::class])
class TouchModeMenuTest {
    // The menu does not use a device identity. AndroidKeyStore is unavailable on the JVM.
    @Implements(DeviceIdentityStore::class, isInAndroidSdk = false)
    class NoDeviceIdentity {
        @Implementation
        fun __constructor__(context: Context) = Unit
    }

    @Test
    fun directIsDefaultAndTheSelectedModeSurvivesActivityRecreation() {
        val controller = Robolectric.buildActivity(MainActivity::class.java).setup()
        try {
            val action = controller.get().action("改用触控板")
            assertTrue(action.performClick())
            assertEquals("改用直触", action.text.toString())

            controller.recreate()
            assertTrue(controller.get().action("改用直触").performClick())
            controller.recreate()
            controller.get().action("改用触控板")
        } finally {
            controller.pause().stop().destroy()
        }
    }

    @Test
    fun savedTrackpadPreferenceBeatsNewDefaultsAndLegacyKeys() {
        val app = RuntimeEnvironment.getApplication()
        val legacy = app.getSharedPreferences("gesture_settings", Context.MODE_PRIVATE)
        legacy.edit().putBoolean("direct_input", false).putInt("scroll_step", 30).apply()
        val restored = RemoteControlSettings.load(app)
        assertFalse(restored.direct)
        assertEquals(12, restored.scrollStep)
        val chosen = restored.copy(
            direct = true, classicTrackpad = true, scrollStep = 6,
            orientation = RemoteOrientation.PORTRAIT, cursorPercent = 140,
        )
        chosen.save(app)
        assertEquals(chosen, RemoteControlSettings.load(app))
        chosen.copy(direct = false).save(app)
        legacy.edit().clear().apply()
        assertFalse(RemoteControlSettings.load(app).direct)
    }

    @Test
    fun cancelledSettingsDoNotChangeTheLiveMenu() {
        val controller = Robolectric.buildActivity(MainActivity::class.java).setup()
        try {
            val activity = controller.get()
            val panel = activity.findViewById<ViewGroup>(android.R.id.content)
                .descendants.filterIsInstance<Button>().single { it.text == "手势与画面" && it.isShown }
            assertTrue(panel.performClick())
            val dialog = ShadowAlertDialog.getLatestAlertDialog()
            val root = dialog.findViewById<ViewGroup>(android.R.id.content)
            val direct = root.descendants.filterIsInstance<CheckBox>().single { it.text == "直触模式" }
            assertTrue(direct.isChecked)
            direct.performClick()
            dialog.getButton(AlertDialog.BUTTON_NEGATIVE).performClick()
            shadowOf(Looper.getMainLooper()).idle()
            assertTrue(RemoteControlSettings.load(activity).direct)
            assertTrue(panel.performClick())
            val updated = ShadowAlertDialog.getLatestAlertDialog()
            updated.findViewById<ViewGroup>(android.R.id.content).descendants.filterIsInstance<CheckBox>()
                .single { it.text == "直触模式" }.performClick()
            updated.getButton(AlertDialog.BUTTON_POSITIVE).performClick()
            shadowOf(Looper.getMainLooper()).idle()
            assertFalse(RemoteControlSettings.load(activity).direct)
            activity.action("改用直触")
        } finally {
            controller.pause().stop().destroy()
        }
    }

    @Test
    fun freePanIsOptInAndRecommendedSettingsRestoreTheDefault() {
        val controller = Robolectric.buildActivity(MainActivity::class.java).setup()
        try {
            var activity = controller.get()
            fun openSettings(): AlertDialog {
                val panel = activity.findViewById<ViewGroup>(android.R.id.content)
                    .descendants.filterIsInstance<Button>().single { it.text == "手势与画面" && it.isShown }
                assertTrue(panel.performClick())
                return ShadowAlertDialog.getLatestAlertDialog()
            }
            fun AlertDialog.freePan() = findViewById<ViewGroup>(android.R.id.content)
                .descendants.filterIsInstance<CheckBox>().single { it.text == "直触可自由平移画面" }

            openSettings().apply {
                assertFalse(freePan().isChecked)
                freePan().performClick()
                getButton(AlertDialog.BUTTON_NEGATIVE).performClick()
            }
            shadowOf(Looper.getMainLooper()).idle()
            assertFalse(RemoteControlSettings.load(activity).freePan)

            openSettings().apply {
                assertFalse(freePan().isChecked)
                freePan().performClick()
                getButton(AlertDialog.BUTTON_POSITIVE).performClick()
            }
            shadowOf(Looper.getMainLooper()).idle()
            assertTrue(RemoteControlSettings.load(activity).freePan)

            controller.recreate()
            activity = controller.get()
            openSettings().apply {
                assertTrue(freePan().isChecked)
                getButton(AlertDialog.BUTTON_NEUTRAL).performClick()
                assertFalse(freePan().isChecked)
                assertTrue(RemoteControlSettings.load(activity).freePan)
                getButton(AlertDialog.BUTTON_POSITIVE).performClick()
            }
            shadowOf(Looper.getMainLooper()).idle()
            assertFalse(RemoteControlSettings.load(activity).freePan)
        } finally {
            controller.pause().stop().destroy()
        }
    }

    @Test
    fun temporaryInviteIsSeparateFromDiagnosticsAndClearedOnCollapse() {
        val controller = Robolectric.buildActivity(MainActivity::class.java).setup()
        try {
            val root = controller.get().findViewById<ViewGroup>(android.R.id.content)
            val toggle = root.descendants.filterIsInstance<Button>().single { it.text == "使用临时邀请" }
            val field = root.descendants.filterIsInstance<android.widget.EditText>()
                .single { it.hint?.toString()?.startsWith("wss://") == true }
            assertFalse(field.isShown)
            assertTrue(toggle.performClick())
            assertTrue(field.isShown)
            assertFalse(field.isSaveEnabled)
            field.setText("wss://example.invalid/signal#test")
            assertTrue(toggle.performClick())
            assertFalse(field.isShown)
            assertEquals("", field.text.toString())
        } finally {
            controller.pause().stop().destroy()
        }
    }

    private fun MainActivity.action(label: String): Button {
        val root = findViewById<ViewGroup>(android.R.id.content)
        val buttons = root.descendants.filterIsInstance<Button>()
        val menu = buttons.single { it.contentDescription == "展开远程操作" }
        assertTrue(menu.performClick())
        val action = buttons.single { it.text.toString() == label }
        assertEquals(View.VISIBLE, (action.parent as View).visibility)
        return action
    }
}
