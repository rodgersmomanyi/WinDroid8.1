package tech.rtmhd.windroid81.tools

import java.util.concurrent.ConcurrentHashMap
import java.util.concurrent.atomic.AtomicInteger

/** Tracks async background tasks (downloads, FFU extraction, archive ops) for SystemMonitorActivity. */
object TaskMonitor {
    data class TaskInfo(val id: Int, val label: String, var status: String, val startedMs: Long, var doneMs: Long = 0L)

    private val seq = AtomicInteger(1)
    private val tasks = ConcurrentHashMap<Int, TaskInfo>()

    fun start(label: String): Int {
        val id = seq.getAndIncrement()
        tasks[id] = TaskInfo(id, label, "Running", System.currentTimeMillis())
        trim()
        return id
    }

    fun update(id: Int, status: String) {
        tasks[id]?.status = status
    }

    fun finish(id: Int, status: String = "Done") {
        tasks[id]?.let {
            it.status = status
            it.doneMs = System.currentTimeMillis()
        }
    }

    fun snapshot(): List<TaskInfo> = tasks.values.sortedByDescending { it.id }

    private fun trim() {
        if (tasks.size > 40) {
            tasks.values.filter { it.doneMs > 0L }.sortedBy { it.doneMs }.take(tasks.size - 40).forEach { tasks.remove(it.id) }
        }
    }
}
