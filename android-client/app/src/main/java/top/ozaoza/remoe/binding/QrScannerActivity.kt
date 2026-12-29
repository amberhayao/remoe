package top.ozaoza.remoe.binding

import android.Manifest
import android.app.Activity
import android.content.Intent
import android.content.pm.PackageManager
import android.graphics.Color
import android.graphics.drawable.GradientDrawable
import android.net.Uri
import android.os.Bundle
import android.util.Size
import android.view.Gravity
import android.widget.Button
import android.widget.FrameLayout
import android.widget.LinearLayout
import android.widget.TextView
import androidx.activity.ComponentActivity
import androidx.activity.result.PickVisualMediaRequest
import androidx.activity.result.contract.ActivityResultContracts
import androidx.camera.core.CameraSelector
import androidx.camera.core.ExperimentalGetImage
import androidx.camera.core.ImageAnalysis
import androidx.camera.core.Preview
import androidx.camera.core.resolutionselector.ResolutionSelector
import androidx.camera.core.resolutionselector.ResolutionStrategy
import androidx.camera.lifecycle.ProcessCameraProvider
import androidx.camera.view.PreviewView
import androidx.core.content.ContextCompat
import com.google.mlkit.vision.barcode.BarcodeScannerOptions
import com.google.mlkit.vision.barcode.BarcodeScanning
import com.google.mlkit.vision.barcode.common.Barcode
import com.google.mlkit.vision.common.InputImage
import java.util.concurrent.Executors
import java.util.concurrent.atomic.AtomicBoolean

/**
 * Scans a remoe bind QR code and returns the invite string in [EXTRA_RESULT].
 *
 * **Two ways in, one way out.** The camera is the default and needs nothing else — point it at the
 * code on the web page. Underneath it sits a "pick a picture" button, which decodes a QR from an
 * image already on the phone: a screenshot taken on the device, or a picture sent over. That matters
 * while developing, when the QR is on a desktop screen and holding a phone up to it is not always
 * practical.
 *
 * Both paths funnel into [completeWith], so which payload counts as "the invite" is decided in one
 * place (see [QrPayload]) — the alternative is the classic "the same QR works from the camera but not
 * from the picture" bug.
 */
@androidx.annotation.OptIn(markerClass = [ExperimentalGetImage::class])
class QrScannerActivity : ComponentActivity() {
    private val analyzerExecutor = Executors.newSingleThreadExecutor()
    private val processing = AtomicBoolean(false)
    private val finished = AtomicBoolean(false)

    /** Guards the picture path only; the camera has its own [processing] flag. */
    private val imageProcessing = AtomicBoolean(false)

    private val scanner by lazy {
        BarcodeScanning.getClient(
            BarcodeScannerOptions.Builder()
                .setBarcodeFormats(Barcode.FORMAT_QR_CODE)
                .build(),
        )
    }
    private lateinit var previewView: PreviewView
    private lateinit var messageView: TextView
    private val permissionLauncher = registerForActivityResult(
        ActivityResultContracts.RequestPermission(),
    ) { granted -> if (granted) startCamera() else showError("需要相机权限才能用相机扫描（也可以点下面的按钮扫图片）") }

    /**
     * Picture picker.
     *
     * The system photo picker hands back a read grant for the one file chosen, so this needs **no**
     * storage or media permission on any Android version; on releases without the picker it falls
     * back to the document picker, which is equally permission-free.
     */
    private val pickImageLauncher = registerForActivityResult(
        ActivityResultContracts.PickVisualMedia(),
    ) { uri -> if (uri != null) scanImage(uri) }

    override fun onCreate(savedInstanceState: Bundle?) {
        super.onCreate(savedInstanceState)
        previewView = PreviewView(this).apply {
            implementationMode = PreviewView.ImplementationMode.PERFORMANCE
            scaleType = PreviewView.ScaleType.FILL_CENTER
        }
        messageView = TextView(this).apply {
            text = "对准网页上的 remoe 二维码"
            textSize = 17f
            setTextColor(Color.WHITE)
            setBackgroundColor(Color.argb(190, 8, 11, 16))
            setPadding(dp(18), dp(14), dp(18), dp(14))
            gravity = Gravity.CENTER
        }
        setContentView(
            FrameLayout(this).apply {
                setBackgroundColor(Color.BLACK)
                addView(previewView, FrameLayout.LayoutParams(-1, -1))
                addView(
                    LinearLayout(this@QrScannerActivity).apply {
                        orientation = LinearLayout.VERTICAL
                        addView(messageView, LinearLayout.LayoutParams(-1, -2))
                        addView(
                            buildPickImageButton(),
                            LinearLayout.LayoutParams(-1, dp(52)).apply { topMargin = dp(1) },
                        )
                    },
                    FrameLayout.LayoutParams(-1, -2, Gravity.BOTTOM),
                )
            },
        )
        if (ContextCompat.checkSelfPermission(this, Manifest.permission.CAMERA) ==
            PackageManager.PERMISSION_GRANTED
        ) {
            startCamera()
        } else {
            permissionLauncher.launch(Manifest.permission.CAMERA)
        }
    }

    /** A plain drawn button: the scanner screen has no theme of its own to inherit a style from. */
    private fun buildPickImageButton(): Button = Button(this).apply {
        text = "从图片／截图扫描"
        textSize = 15f
        isAllCaps = false
        setTextColor(Color.rgb(226, 234, 242))
        background = GradientDrawable().apply {
            cornerRadius = dp(8).toFloat()
            setColor(Color.argb(235, 26, 33, 43))
            setStroke(dp(1), Color.rgb(70, 84, 102))
        }
        minWidth = 0
        minimumWidth = 0
        minHeight = 0
        minimumHeight = 0
        setOnClickListener {
            if (finished.get()) return@setOnClickListener
            pickImageLauncher.launch(
                PickVisualMediaRequest(ActivityResultContracts.PickVisualMedia.ImageOnly),
            )
        }
    }

    private fun startCamera() {
        val future = ProcessCameraProvider.getInstance(this)
        future.addListener({
            if (isFinishing || isDestroyed) return@addListener
            try {
                val provider = future.get()
                val preview = Preview.Builder().build().also {
                    it.surfaceProvider = previewView.surfaceProvider
                }
                val analysis = ImageAnalysis.Builder()
                    .setResolutionSelector(
                        ResolutionSelector.Builder()
                            .setResolutionStrategy(
                                ResolutionStrategy(
                                    Size(1280, 720),
                                    ResolutionStrategy.FALLBACK_RULE_CLOSEST_LOWER_THEN_HIGHER,
                                ),
                            )
                            .build(),
                    )
                    .setBackpressureStrategy(ImageAnalysis.STRATEGY_KEEP_ONLY_LATEST)
                    .build()
                analysis.setAnalyzer(analyzerExecutor) { proxy ->
                    val image = proxy.image
                    if (image == null || !processing.compareAndSet(false, true)) {
                        proxy.close()
                        return@setAnalyzer
                    }
                    scanner.process(InputImage.fromMediaImage(image, proxy.imageInfo.rotationDegrees))
                        .addOnSuccessListener { codes ->
                            // Silent on a miss: a live camera sees empty frames constantly, and saying
                            // so every frame would just flicker over the hint.
                            if (completeWith(codes.map { it.rawValue }, reportMiss = false)) {
                                provider.unbindAll()
                            }
                        }
                        .addOnCompleteListener {
                            processing.set(false)
                            proxy.close()
                        }
                }
                provider.unbindAll()
                provider.bindToLifecycle(this, CameraSelector.DEFAULT_BACK_CAMERA, preview, analysis)
            } catch (error: Exception) {
                showError("无法启动相机：${error.message}")
            }
        }, ContextCompat.getMainExecutor(this))
    }

    /**
     * Decodes a QR out of a picture the user picked.
     *
     * A miss here **is** worth reporting (unlike the camera path): the user chose one specific image
     * and is waiting for an answer, and a wrong pick should be correctable by picking another one —
     * hence no `finished` flag on this path.
     */
    private fun scanImage(uri: Uri) {
        if (finished.get() || !imageProcessing.compareAndSet(false, true)) return
        messageView.setTextColor(Color.WHITE)
        messageView.text = "正在识别图片里的二维码…"
        val image = try {
            InputImage.fromFilePath(this, uri)
        } catch (error: Exception) {
            imageProcessing.set(false)
            showError("读不出这张图片：${error.message ?: error.javaClass.simpleName}")
            return
        }
        scanner.process(image)
            .addOnSuccessListener { codes ->
                imageProcessing.set(false)
                completeWith(codes.map { it.rawValue }, reportMiss = true)
            }
            .addOnFailureListener { error ->
                imageProcessing.set(false)
                showError("识别失败：${error.message ?: error.javaClass.simpleName}")
            }
    }

    /**
     * Both scan paths end here: hand back the first payload that is a real invite.
     *
     * @return true when the activity is finishing (so the camera knows to unbind).
     */
    private fun completeWith(rawValues: List<String?>, reportMiss: Boolean): Boolean {
        val value = QrPayload.firstUsable(rawValues) { raw ->
            runCatching { BindInviteParser.parse(raw) }.isSuccess
        }
        if (value == null) {
            if (reportMiss) {
                showError("这张图片里没有 remoe 二维码 —— 换一张，或用相机对准")
            }
            return false
        }
        if (!finished.compareAndSet(false, true)) return true
        setResult(Activity.RESULT_OK, Intent().putExtra(EXTRA_RESULT, value))
        finish()
        return true
    }

    private fun showError(message: String) {
        messageView.text = message
        messageView.setTextColor(Color.rgb(255, 150, 145))
    }

    override fun onDestroy() {
        scanner.close()
        analyzerExecutor.shutdownNow()
        super.onDestroy()
    }

    private fun dp(value: Int) = (value * resources.displayMetrics.density).toInt()

    companion object {
        const val EXTRA_RESULT = "remoe_qr_result"
    }
}
