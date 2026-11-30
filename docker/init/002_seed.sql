-- 样例数据：方便一重建就有东西可玩
-- 注意：这些只在"数据目录为空"时执行一次（reset.sh 会 down -v 清掉）

-- INSERT INTO roles (uid, rid, nick_name, sex, level, exp, balance, head_id, profile, data)
-- VALUES
--   (10086, 1, 'Ace',  1, 12, 3400,  1234567890123, 7, 'hello',
--    '{"vip": true, "settings": {"lang": "zh"}, "generals": [{"id": 1, "cfgId": 1001}, {"id": 2, "cfgId": 1002}]}'),
--   (10087, 2, 'Bob',  0,  5,  800,            9876, 3, '',
--    '{"vip": false, "settings": {"lang": "en"}, "generals": []}')
-- ON CONFLICT (uid) DO NOTHING;

-- INSERT INTO role_city (city_id, uid, name, x, y, is_main, level, durable, data)
-- VALUES
--   (1001, 10086, '主城', 100, 200, true,  5, 1000, '{"facilities": [{"type": 1, "level": 3}]}'),
--   (1002, 10086, '分城', 110, 210, false, 2,  500, '{"facilities": []}'),
--   (2001, 10087, '主城', 300, 400, true,  3,  800, '{"facilities": []}')
-- ON CONFLICT (city_id) DO NOTHING;
