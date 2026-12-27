package top.ozaoza.remoe

import android.content.Context
import android.view.View
import android.view.ViewGroup
import android.widget.Button
import androidx.core.view.descendants
import org.junit.Assert.assertEquals
import org.junit.Assert.assertTrue
import org.junit.Test
import org.junit.runner.RunWith
import org.robolectric.Robolectric
import org.robolectric.RobolectricTestRunner
import org.robolectric.annotation.Config
import org.robolectric.annotation.Implementation
import org.robolectric.annotation.Implements
import top.ozaoza.remoe.auth.DeviceIdentityStore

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
    fun trackpadIsDefaultAndTheSelectedModeSurvivesActivityRecreation() {
        val controller = Robolectric.buildActivity(MainActivity::class.java).setup()
        try {
            val action = controller.get().action("改用直触")
            assertTrue(action.performClick())
            assertEquals("改用触控板", action.text.toString())

            controller.recreate()
            assertTrue(controller.get().action("改用触控板").performClick())
            controller.recreate()
            controller.get().action("改用直触")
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
