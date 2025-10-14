#include "philosopher.h"

// TODO: define some sem if you need

static int chop[PHI_NUM];

void init() {
  // init some sem if you need
  for (int i = 0; i < PHI_NUM; ++i) chop[i] = sem_open(1);
}

void philosopher(int id) {
  // implement philosopher, remember to call `eat` and `think`
  int left  = id;
  int right = (id + 1) % PHI_NUM;

  while (1) {
    // 经典避免死锁策略：奇偶哲学家反向拿筷子
    if ((id & 1) == 0) { P(chop[left]);  P(chop[right]); }
    else               { P(chop[right]); P(chop[left]);  }

    eat(id);

    V(chop[left]);
    V(chop[right]);

    think(id);
  }
}
