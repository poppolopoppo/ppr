WITH host AS (
    SELECT a.globalTid, a.start, a.correlationId, s.value AS api
    FROM VULKAN_API a JOIN StringIds s ON a.nameId = s.id
    WHERE s.value IN ('vkQueuePresentKHR', 'vkQueueSubmit')
), presents AS (
    SELECT globalTid, start AS present,
           lag(start) OVER (PARTITION BY globalTid ORDER BY start) AS previous
    FROM host WHERE api = 'vkQueuePresentKHR'
), workloads AS (
    SELECT w.globalTid, w.correlationId, w.gpu, w.contextId, w.start,
           w."end" AS stop, a.value AS api, l.value AS label
    FROM VULKAN_WORKLOAD w
    JOIN StringIds a ON w.nameId = a.id
    LEFT JOIN StringIds l ON w.textId = l.id
    WHERE w."end" - w.start > 1
), submits AS (
    SELECT p.globalTid, p.present, h.correlationId,
           row_number() OVER (PARTITION BY p.globalTid, p.present ORDER BY h.start) AS ordinal
    FROM presents p JOIN host h
        ON p.globalTid = h.globalTid AND h.start BETWEEN p.previous AND p.present
    WHERE h.api = 'vkQueueSubmit'
), queue AS (
    SELECT s.globalTid, s.present, s.ordinal, w.globalTid AS gpu_tid, w.gpu, w.contextId, w.start, w.stop
    FROM submits s JOIN workloads w
        ON s.correlationId = w.correlationId
    WHERE w.api = 'vkQueueSubmit' AND w.label IS NULL
), frames AS (
    SELECT globalTid, present, min(gpu) AS gpu, min(contextId) AS ctx, min(gpu_tid) AS gpu_tid,
           min(CASE WHEN ordinal = 1 THEN start END) AS scene_start,
           max(CASE WHEN ordinal = 1 THEN stop END) AS scene_stop,
           sum(stop - start) AS frame_ns
    FROM queue
    GROUP BY globalTid, present
    HAVING count(*) = 3 AND count(DISTINCT ordinal) = 3 AND max(ordinal) = 3
       AND count(DISTINCT gpu) = 1 AND count(DISTINCT contextId) = 1 AND count(DISTINCT gpu_tid) = 1
       AND max(CASE WHEN ordinal = 1 THEN stop END) <= min(CASE WHEN ordinal = 2 THEN start END)
       AND max(CASE WHEN ordinal = 2 THEN stop END) <= min(CASE WHEN ordinal = 3 THEN start END)
), terrain AS (
    SELECT f.globalTid, f.present,
           sum(w.stop - w.start) AS terrain_ns
    FROM frames f JOIN workloads w
        ON w.globalTid = f.gpu_tid AND w.gpu = f.gpu AND w.contextId = f.ctx
       AND w.start >= f.scene_start AND w.stop <= f.scene_stop
    WHERE w.api = 'vkCmdBeginDebugUtilsLabelEXT'
       AND w.label IN ('Grid.Terrain.Opaque', 'Grid.Terrain.Translucent')
    GROUP BY f.globalTid, f.present
    HAVING count(*) = 2 AND count(DISTINCT w.label) = 2
       AND max(CASE WHEN w.label = 'Grid.Terrain.Opaque' THEN w.stop END) <=
           min(CASE WHEN w.label = 'Grid.Terrain.Translucent' THEN w.start END)
)
SELECT f.gpu, count(*) AS frame_count, count(t.terrain_ns) AS terrain_count,
       min(f.frame_ns) AS frame_min_ns, quantile_cont(f.frame_ns, .25) AS frame_q1_ns,
       median(f.frame_ns) AS frame_median_ns, quantile_cont(f.frame_ns, .75) AS frame_q3_ns,
       max(f.frame_ns) AS frame_max_ns,
       min(t.terrain_ns) AS terrain_min_ns, quantile_cont(t.terrain_ns, .25) AS terrain_q1_ns,
       median(t.terrain_ns) AS terrain_median_ns, quantile_cont(t.terrain_ns, .75) AS terrain_q3_ns,
       max(t.terrain_ns) AS terrain_max_ns
FROM frames f LEFT JOIN terrain t USING (globalTid, present)
GROUP BY f.gpu LIMIT 4
