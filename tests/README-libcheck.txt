lib_check.sh —— 库函数功能验证（不是"能加载"，是真调用真出值）
  用法: sh tests/lib_check.sh
  覆盖: str/list/map/bytes/fmt/sort/path/time/rand/env/os/test/json/args/utf8 共 15 个模块（标准库现在一共 28 个：errno/glob/tty/event/dyn/gui/ui/input_event/glob/math/os/手机 等还没进这个脚本）
  产出: 库API手册.md 里每个函数都该在这里有对应用例
