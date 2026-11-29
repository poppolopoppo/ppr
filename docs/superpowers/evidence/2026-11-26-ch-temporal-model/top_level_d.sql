WITH labels AS (
    SELECT s.value AS stage, w.start AS t, (w."end" - w.start)/1e6 AS ms
    FROM VULKAN_WORKLOAD w
    JOIN StringIds s ON w.textId = s.id
    JOIN StringIds a ON w.nameId = a.id
    WHERE a.value = 'vkCmdBeginDebugUtilsLabelEXT' AND w."end" > w.start
      AND s.value IN ('WorldLighting.Hrc.Source', 'WorldLighting.Hrc.Up',
                      'WorldLighting.Hrc.Sky', 'WorldLighting.Hrc.Down')
), ordered AS (
    SELECT stage, lag(stage) OVER (ORDER BY t) AS preceding,
           lead(stage) OVER (ORDER BY t) AS following,
           lag(ms) OVER (ORDER BY t) AS before_ms,
           lead(ms) OVER (ORDER BY t) AS after_ms
    FROM labels
)
SELECT count(*) AS n, median(before_ms) AS up_ms, median(after_ms) AS down_ms,
       median(before_ms + after_ms) AS pair_ms
FROM ordered
WHERE stage = 'WorldLighting.Hrc.Sky' AND preceding = 'WorldLighting.Hrc.Up'
  AND following = 'WorldLighting.Hrc.Down'
LIMIT 1
