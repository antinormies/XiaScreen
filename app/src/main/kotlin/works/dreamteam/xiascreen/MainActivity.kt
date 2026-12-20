package works.dreamteam.xiascreen

import android.os.Bundle
import androidx.activity.ComponentActivity
import androidx.activity.compose.setContent
import androidx.activity.enableEdgeToEdge
import androidx.activity.viewModels
import androidx.compose.runtime.getValue
import androidx.lifecycle.Lifecycle
import androidx.lifecycle.compose.collectAsStateWithLifecycle
import androidx.lifecycle.lifecycleScope
import androidx.lifecycle.repeatOnLifecycle
import androidx.lifecycle.viewmodel.initializer
import androidx.lifecycle.viewmodel.viewModelFactory
import kotlinx.coroutines.launch
import works.dreamteam.xiascreen.ui.XiaScreenApp

class MainActivity : ComponentActivity() {
    private val viewModel by viewModels<CompanionViewModel> {
        viewModelFactory {
            initializer {
                CompanionViewModel(
                    statusSource = LoopbackStatusSource(),
                    preferences = CompanionPreferences(applicationContext.companionPreferencesStore),
                )
            }
        }
    }

    override fun onCreate(savedInstanceState: Bundle?) {
        super.onCreate(savedInstanceState)
        enableEdgeToEdge()

        setContent {
            val state by viewModel.state.collectAsStateWithLifecycle()
            XiaScreenApp(state = state, onAction = viewModel::onAction)
        }

        lifecycleScope.launch {
            repeatOnLifecycle(Lifecycle.State.STARTED) {
                viewModel.monitorConnection()
            }
        }
    }
}
