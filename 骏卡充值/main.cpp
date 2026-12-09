/*【P139r】骏卡充值 —— 独立程序
  就是执行器里那个「骏卡日氪 · 卡池与台账」窗口，原样搬出来单独跑。
  界面、操作、数据文件都和执行器完全一致，只是不依赖游戏窗口和轨道任务。*/
#include "../轨道执行器/junka_config.h"

int WINAPI WinMain(HINSTANCE, HINSTANCE, LPSTR, int)
{
  EditJunkaConfig(nullptr); // 模态：点「取消」关掉后返回，程序退出
  return 0;
}
