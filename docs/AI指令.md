1.执行命令给我，执行命令给我，我把结果返给他，在验证；不准自行编译
2.查看文件：@docs，@include，@scr
3.不过度设计
4.prompt：请你在回答前，先问我问题。要求:一次只问一个问题。根据我的回答，继续追问。直到你有95%的信心理解我的真实需求和目标。然后才给出方案
5.有大修改写入/docs/CONTEXT.md
6.验证时先确认程序实际使用的数据库路径。如果从仓库根目录执行 `.\bin\posix.exe`，且 `bin/config.ini` 中 `path=./gateway.db`，则当前实际写入的数据库通常是 `.\bin\gateway.db`
7.PowerShell 下调用 `curl.exe` 发送 JSON 时，优先使用 `--data-raw`；若转义不稳定，可改用 `Invoke-RestMethod`
