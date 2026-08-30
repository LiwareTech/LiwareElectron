/*
LiwareTidelUI.h
锂物科技 浪潮UI 底层文件

Version: 0.0.1
latest: 2025-11-22 23:52 P.M.
*/
double UIspeed = 6.0;

struct AnimationFrameTemp{
    unsigned Frame_counter;
    int Frame_temp[40];
};

struct NormalWindow{
    int x, y, w, h, r;
    int x_trg, y_trg, w_trg, h_trg, r_trg;
    short mode;
    AnimationFrameTemp x_temp;
    AnimationFrameTemp y_temp;
    AnimationFrameTemp w_temp;
    AnimationFrameTemp h_temp;
    AnimationFrameTemp r_temp;
};


int Animation_temp[41];

bool Animation_Calc(int a /* 初始值 */, int a_trg /* 目标值*/, double UIspeed /* 运算速度 */, short mode){
    if (UIspeed <= 1.0){
        UIspeed = 1.1;
    }
    if (mode == 1){ //初代非线性
        int a_run_temp = a;
        for (int i = 0; i < 40; i++){
            a_run_temp += (a_trg - a_run_temp) / UIspeed;
            if (abs(a_trg - a_run_temp) <= 1){
                a_run_temp = a_trg;
            }
            Animation_temp[i] = a_run_temp;
        }
        return true;
    }
    return false;
}