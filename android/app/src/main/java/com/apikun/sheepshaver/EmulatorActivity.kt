/*
 * SheepShaver for Android - emulator screen
 *
 * Hosts the Mac display in a SurfaceView (kept at the aspect ratio of the
 * requested video mode), feeds touch/pen/mouse/keyboard input to the
 * emulator and offers a translucent Material app bar plus a row of
 * on-screen Mac modifier keys.
 */
package com.apikun.sheepshaver

import android.annotation.SuppressLint
import android.content.Intent
import android.graphics.Rect
import android.os.Bundle
import android.view.Gravity
import android.view.KeyEvent
import android.view.MotionEvent
import android.view.Surface
import android.view.SurfaceHolder
import android.view.SurfaceView
import android.view.View
import android.view.ViewGroup
import android.view.WindowManager
import android.view.inputmethod.InputMethodManager
import android.widget.EditText
import android.widget.FrameLayout
import android.widget.TextView
import androidx.appcompat.app.AppCompatActivity
import androidx.appcompat.widget.Toolbar
import com.google.android.material.dialog.MaterialAlertDialogBuilder

class EmulatorActivity : AppCompatActivity(), NativeBridge.Listener {

    private lateinit var surfaceContainer: FrameLayout
    private lateinit var macView: MacSurfaceView
    private lateinit var toolbar: Toolbar
    private lateinit var modifiers: View
    private lateinit var statusOverlay: View
    private lateinit var statusText: TextView
    private lateinit var hiddenInput: EditText

    private var macWidth = 800
    private var macHeight = 600

    private val stickyKeys = HashMap<Int, Boolean>()   // keycode -> engaged
    private var secondFingerDown = false
    private var bootedHere = false

    // ------------------------------------------------------------------
    // Lifecycle
    // ------------------------------------------------------------------

    override fun onCreate(savedInstanceState: Bundle?) {
        super.onCreate(savedInstanceState)
        setContentView(R.layout.activity_emulator)

        val cfg = SettingsStore.bootConfig(this)
        macWidth = cfg.screenWidth
        macHeight = cfg.screenHeight

        surfaceContainer = findViewById(R.id.surface_container)
        macView = findViewById(R.id.mac_surface)
        toolbar = findViewById(R.id.emulator_toolbar)
        modifiers = findViewById(R.id.modifier_bar)
        statusOverlay = findViewById(R.id.status_overlay)
        statusText = findViewById(R.id.status_text)
        hiddenInput = findViewById(R.id.hidden_input)

        setSupportActionBar(toolbar)
        supportActionBar?.setTitle(R.string.app_name)
        supportActionBar?.setDisplayHomeAsUpEnabled(false)

        macView.setAspectRatio(macWidth, macHeight)
        macView.holder.addCallback(object : SurfaceHolder.Callback {
            override fun surfaceCreated(holder: SurfaceHolder) {
                NativeBridge.nativeSetSurface(holder.surface)
            }

            override fun surfaceChanged(holder: SurfaceHolder, format: Int, width: Int, height: Int) {
                NativeBridge.nativeSetDisplaySize(
                    resources.displayMetrics.widthPixels,
                    resources.displayMetrics.heightPixels
                )
            }

            override fun surfaceDestroyed(holder: SurfaceHolder) {
                NativeBridge.nativeSetSurface(null)
            }
        })

        setupInput()
        setupModifiers()
        setupSoftKeyboardCapture()

        toolbar.setOnMenuItemClickListener { item ->
            when (item.itemId) {
                R.id.action_pause_resume -> togglePause()
                R.id.action_keyboard -> {
                    toggleSoftKeyboard()
                    true
                }
                R.id.action_about -> {
                    AboutDialog.show(this)
                    true
                }
                R.id.action_quit -> {
                    confirmQuit()
                    true
                }
                else -> false
            }
        }

        findViewById<View>(R.id.status_boot_again).setOnClickListener { restartApp() }
        findViewById<View>(R.id.status_close).setOnClickListener { finish() }

        NativeBridge.listener = this
        hideSystemUi()
        window.addFlags(WindowManager.LayoutParams.FLAG_KEEP_SCREEN_ON)
    }

    override fun onResume() {
        super.onResume()
        hideSystemUi()

        if (!NativeBridge.nativeIsRunning() && !VmManager.hasRom(this)) {
            finish()
            return
        }

        if (!NativeBridge.nativeIsRunning()) {
            // Boot only from a clean start (not after a configuration change)
            if (bootedHere) {
                showStatus(getString(R.string.mac_stopped))
            } else {
                bootedHere = true
                VmManager.writePrefs(this, SettingsStore.bootConfig(this))
                NativeBridge.nativeSetDisplaySize(
                    resources.displayMetrics.widthPixels,
                    resources.displayMetrics.heightPixels
                )
                statusOverlay.visibility = View.GONE
                if (!NativeBridge.nativeStart(VmManager.vmdir(this).absolutePath)) {
                    showStatus(getString(R.string.mac_start_failed))
                }
            }
        } else {
            statusOverlay.visibility = View.GONE
            NativeBridge.nativePause(false)
        }
    }

    override fun onPause() {
        super.onPause()
        NativeBridge.nativePause(true)
    }

    override fun onDestroy() {
        super.onDestroy()
        if (isFinishing) {
            NativeBridge.listener = null
        }
    }

    // ------------------------------------------------------------------
    // NativeBridge.Listener (emulator thread -> main thread)
    // ------------------------------------------------------------------

    override fun onStarted() {
        runOnUiThread { statusOverlay.visibility = View.GONE }
    }

    override fun onQuit() {
        runOnUiThread { showStatus(getString(R.string.mac_stopped)) }
    }

    override fun onError(message: String) {
        runOnUiThread { showStatus(message) }
    }

    override fun onWarning(message: String) {
        runOnUiThread {
            android.widget.Toast.makeText(this, message, android.widget.Toast.LENGTH_LONG).show()
        }
    }

    private fun showStatus(text: String) {
        statusText.text = text
        statusOverlay.visibility = View.VISIBLE
    }

    // ------------------------------------------------------------------
    // Immersive full screen
    // ------------------------------------------------------------------

    private fun hideSystemUi() {
        window.decorView.systemUiVisibility = (
                View.SYSTEM_UI_FLAG_IMMERSIVE_STICKY
                        or View.SYSTEM_UI_FLAG_FULLSCREEN
                        or View.SYSTEM_UI_FLAG_HIDE_NAVIGATION
                        or View.SYSTEM_UI_FLAG_LAYOUT_STABLE
                        or View.SYSTEM_UI_FLAG_LAYOUT_FULLSCREEN
                        or View.SYSTEM_UI_FLAG_LAYOUT_HIDE_NAVIGATION
                )
    }

    // ------------------------------------------------------------------
    // Input: touch / pen / mouse
    // ------------------------------------------------------------------

    @SuppressLint("ClickableViewAccessibility")
    private fun setupInput() {
        macView.setOnTouchListener { _, event -> handleTouch(event) }
    }

    private fun handleTouch(event: MotionEvent): Boolean {
        when (event.actionMasked) {
            MotionEvent.ACTION_DOWN, MotionEvent.ACTION_POINTER_DOWN -> {
                if (event.actionMasked == MotionEvent.ACTION_POINTER_DOWN && event.pointerCount == 2) {
                    // Second finger = right click
                    secondFingerDown = true
                    NativeBridge.nativeMouseButton(1, true)
                    NativeBridge.nativeMouseButton(1, false)
                } else if (event.actionIndex == 0) {
                    sendMousePosition(event.x, event.y)
                    NativeBridge.nativeMouseButton(0, true)
                }
                return true
            }
            MotionEvent.ACTION_MOVE -> {
                // Track the primary pointer
                sendMousePosition(event.getX(0), event.getY(0))
                return true
            }
            MotionEvent.ACTION_UP, MotionEvent.ACTION_POINTER_UP -> {
                if (event.actionMasked == MotionEvent.ACTION_UP) {
                    sendMousePosition(event.x, event.y)
                    NativeBridge.nativeMouseButton(0, false)
                    secondFingerDown = false
                }
                return true
            }
            MotionEvent.ACTION_HOVER_MOVE -> {
                sendMousePosition(event.x, event.y)
                return true
            }
        }
        return false
    }

    private fun sendMousePosition(x: Float, y: Float) {
        val w = macView.width.coerceAtLeast(1)
        val h = macView.height.coerceAtLeast(1)
        val nx = ((x / w) * 10000f).toInt().coerceIn(0, 10000)
        val ny = ((y / h) * 10000f).toInt().coerceIn(0, 10000)
        NativeBridge.nativeMouseMotion(nx, ny)
    }

    override fun dispatchGenericMotionEvent(event: MotionEvent): Boolean {
        if (event.action == MotionEvent.ACTION_SCROLL) {
            val vscroll = event.getAxisValue(MotionEvent.AXIS_VSCROLL)
            if (vscroll != 0f) {
                NativeBridge.nativeWheel(if (vscroll > 0) 1 else -1)
                return true
            }
        }
        return super.dispatchGenericMotionEvent(event)
    }

    override fun dispatchKeyEvent(event: KeyEvent): Boolean {
        if (event.keyCode == KeyEvent.KEYCODE_BACK) {
            if (event.action == KeyEvent.ACTION_UP) {
                confirmQuit()
            }
            return true
        }
        if (event.action == KeyEvent.ACTION_DOWN) {
            NativeBridge.nativeKey(event.keyCode, true)
            val unicode = event.unicodeChar
            if (unicode > 0 && event.repeatCount == 0) NativeBridge.nativeText(unicode)
            return true
        }
        if (event.action == KeyEvent.ACTION_UP) {
            NativeBridge.nativeKey(event.keyCode, false)
            return true
        }
        return super.dispatchKeyEvent(event)
    }

    // ------------------------------------------------------------------
    // On-screen modifier keys
    // ------------------------------------------------------------------

    private fun setupModifiers() {
        bindToggle(R.id.mod_ctrl, KeyEvent.KEYCODE_CTRL_LEFT)
        bindToggle(R.id.mod_alt, KeyEvent.KEYCODE_ALT_LEFT)
        bindToggle(R.id.mod_cmd, KeyEvent.KEYCODE_META_LEFT)
        bindToggle(R.id.mod_shift, KeyEvent.KEYCODE_SHIFT_LEFT)

        bindTap(R.id.mod_esc, KeyEvent.KEYCODE_ESCAPE)
        bindTap(R.id.mod_enter, KeyEvent.KEYCODE_ENTER)
        bindTap(R.id.mod_del, KeyEvent.KEYCODE_DEL)
        bindTap(R.id.mod_up, KeyEvent.KEYCODE_DPAD_UP)
        bindTap(R.id.mod_down, KeyEvent.KEYCODE_DPAD_DOWN)
        bindTap(R.id.mod_left, KeyEvent.KEYCODE_DPAD_LEFT)
        bindTap(R.id.mod_right, KeyEvent.KEYCODE_DPAD_RIGHT)
    }

    private fun bindToggle(resId: Int, keycode: Int) {
        val view = findViewById<View>(resId)
        view.isActivated = false
        view.setOnClickListener {
            val engaged = !(stickyKeys[keycode] ?: false)
            stickyKeys[keycode] = engaged
            view.isActivated = engaged
            NativeBridge.nativeKey(keycode, engaged)
        }
    }

    private fun bindTap(resId: Int, keycode: Int) {
        findViewById<View>(resId).setOnClickListener {
            NativeBridge.nativeKey(keycode, true)
            NativeBridge.nativeKey(keycode, false)
        }
    }

    // ------------------------------------------------------------------
    // Soft keyboard (through a hidden EditText)
    // ------------------------------------------------------------------

    private fun setupSoftKeyboardCapture() {
        hiddenInput.addTextChangedListener(object : android.text.TextWatcher {
            override fun beforeTextChanged(s: CharSequence?, start: Int, count: Int, after: Int) {}
            override fun onTextChanged(s: CharSequence?, start: Int, before: Int, count: Int) {}
            override fun afterTextChanged(s: android.text.Editable?) {
                val text = s?.toString() ?: return
                for (c in text) {
                    NativeBridge.nativeText(c.code)
                }
                s.clear()
            }
        })
    }

    private fun toggleSoftKeyboard(): Boolean {
        val imm = getSystemService(INPUT_METHOD_SERVICE) as InputMethodManager
        if (imm.isActive(hiddenInput)) {
            imm.hideSoftInputFromWindow(hiddenInput.windowToken, 0)
        } else {
            hiddenInput.requestFocus()
            imm.showSoftInput(hiddenInput, InputMethodManager.SHOW_IMPLICIT)
        }
        return true
    }

    // ------------------------------------------------------------------
    // Pause / quit
    // ------------------------------------------------------------------

    private var paused = false

    private fun togglePause(): Boolean {
        paused = !paused
        NativeBridge.nativePause(paused)
        toolbar.menu.findItem(R.id.action_pause_resume)?.setTitle(
            if (paused) R.string.action_resume else R.string.action_pause
        )
        showStatus(getString(if (paused) R.string.mac_paused else R.string.mac_running))
        if (!paused) statusOverlay.visibility = View.GONE
        return true
    }

    private fun confirmQuit() {
        MaterialAlertDialogBuilder(this)
            .setTitle(R.string.quit_title)
            .setMessage(R.string.quit_message)
            .setPositiveButton(R.string.action_quit) { _, _ ->
                if (NativeBridge.nativeIsRunning()) {
                    showStatus(getString(R.string.mac_shutting_down))
                    NativeBridge.nativeStop()
                } else {
                    finish()
                }
            }
            .setNeutralButton(R.string.force_quit) { _, _ ->
                finishAffinity()
            }
            .setNegativeButton(android.R.string.cancel, null)
            .show()
    }

    /** Only one emulator boot per process: restart the app to boot again. */
    private fun restartApp() {
        val intent = packageManager.getLaunchIntentForPackage(packageName)
        intent?.addFlags(Intent.FLAG_ACTIVITY_NEW_TASK or Intent.FLAG_ACTIVITY_CLEAR_TASK)
        startActivity(intent)
        Runtime.getRuntime().exit(0)
    }
}

/**
 * SurfaceView that keeps the aspect ratio of the Mac video mode,
 * letter-boxed inside the available space.
 */
class MacSurfaceView @JvmOverloads constructor(
    context: android.content.Context,
    attrs: android.util.AttributeSet? = null
) : SurfaceView(context, attrs) {

    private var aspectW = 4
    private var aspectH = 3

    fun setAspectRatio(w: Int, h: Int) {
        if (w > 0 && h > 0) {
            aspectW = w
            aspectH = h
            requestLayout()
        }
    }

    override fun onMeasure(widthMeasureSpec: Int, heightMeasureSpec: Int) {
        val availableW = MeasureSpec.getSize(widthMeasureSpec)
        val availableH = MeasureSpec.getSize(heightMeasureSpec)
        var w = availableW
        var h = (w * aspectH / aspectW)
        if (h > availableH) {
            h = availableH
            w = h * aspectW / aspectH
        }
        if (w < 1) w = 1
        if (h < 1) h = 1
        setMeasuredDimension(w, h)
    }
}
