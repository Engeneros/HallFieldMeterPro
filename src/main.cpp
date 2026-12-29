// #include <zephyr/kernel.h>
// #include <zephyr/device.h>
// #include <zephyr/drivers/spi.h>
//#include <zephyr/drivers/gpio.h>
#include <zephyr/sys/printk.h>
#include <zephyr/shell/shell.h>
#include <zephyr/console/console.h>
#include <stdio.h>


// #include <zephyr/net/net_if.h>
// #include <zephyr/net/socket.h>  /* Добавляем стандартные POSIX сокеты */
// #include <zephyr/modbus/modbus.h>
//#include <zephyr/logging/log.h>
//#include <string.h>
//#include <stdint.h>

// #include <zephyr/kernel.h>
// #include <zephyr/drivers/eeprom.h>
// #include <zephyr/device.h>

#include "board_devs.hpp"
#include "gpo.hpp"
#include "ads1234.hpp"
#include "adc_sequencer.hpp"
#include "mbs.hpp"
#include "console.hpp"
//#include "mem.hpp"
#include "abstract_mem.hpp"
#include "uni_time.hpp"

//The function that will be called when
// the user enters a command in the terminal
extern "C"{
    static int cmd_my_test(const struct shell *sh, size_t argc, char **argv)
    {
        Console* ctrl = getConsole();
        if (argc < 2) {
            shell_print(sh, "error: enter string after cmd");
            ctrl->printMenu();
            return -EINVAL;
        }
        ctrl->parser(argc, argv);
        // argv[1] — command argument
 //       printk("Recieved string: %s", argv[1]);
 //       for( int i = 2; i < argc; ++i)
 //           printk(" %s ", argv[i]);
 //       printk("\n");            

        return 0;
    }
}
//We register the “pr” command in the terminal.
SHELL_CMD_REGISTER(_, NULL, "Terminal String Process", cmd_my_test);

/* Получаем указатель на устройство EEPROM из дерева устройств по его метке */
//const struct device *eeprom_dev = DEVICE_DT_GET(DT_NODELABEL(eeprom_at24));

#define ADC_THREAD_PRIORITY 9
struct k_thread adc_thread_data;
K_KERNEL_STACK_MEMBER(adc_thread_stack, 2048);

// #define BKG_THREAD_PRIORITY 14
// struct k_thread bkg_thread_data;
// K_KERNEL_STACK_MEMBER(bkg_thread_stack, 1048); 

union timeToInt
{
    int64_t time;
    int32_t dw[2];
};

static const unsigned int TIME_SIZE = sizeof(timeToInt)/sizeof(int32_t);
void adc_thread_entry(void *arg1, void *arg2, void *arg3)
{
    static struct k_spinlock status_lock;
     k_spinlock_key_t key;
    AdcSequencer* sqr = getAdcSequencer();
    // GPO* grn = getGreenLED();
    GPO* extY = getExtYellowLED();
    sqr->start();
    k_msleep(1200);
//    adData size is number of ADC chanal + size of time in doubleWords  
    int32_t adData[ACQ_CHAN_NUM]; //[TEMPERATURE + 1 + TIME_SIZE];
    timeToInt sTime;
    uint16_t statRg, statConnBits;
    const uint16_t HALL_SENS_CONNECTED = 1 << 5;
    const uint16_t PT1000_CONNECTED = 1 << 6;
    const uint16_t CLEAR_CONN_BITS =  ~(3 << 5);
    while(1) 
    {
        extY->toggle();
        //sTime.time = sqr->getDataT(adData, HALL_SENS_L, TEMPERATURE);
        //sqr->getData(adData, HALL_SENS_L, TEMPERATURE);
        //sqr->getQ(adData); ////getUVData(adData);
        sqr->getUVData(adData);
        adData[TEMPERATURE + 1] = sTime.dw[1];
        adData[TEMPERATURE + 2] = sTime.dw[0];
        refresh_input_regs(adData, HALL_SENS_L,  TEMPERATURE + TIME_SIZE);
        statConnBits = ((adData[HALL_CURRENT] > 400000) && (adData[HALL_CURRENT] < 440000))?  HALL_SENS_CONNECTED : 0;
        statConnBits |= ((adData[TEMPERATURE] > 1000000) && (adData[TEMPERATURE] < 1300000))? PT1000_CONNECTED : 0;
        key = k_spin_lock(&status_lock);
        statRg = CLEAR_CONN_BITS & copyInpReg16b(IR_STATUS);
        statRg |= statConnBits;
        refreshInpReg16b(statRg, IR_STATUS);
        k_spin_unlock(&status_lock, key);
        k_msleep(50);
    }

}

// void bkg_thread_entry(void *arg1, void *arg2, void *arg3)
// {
// //    AdcSequencer* sqr = getAdcSequencer();
//     GPO* grn = getGreenLED();
//     double counter = 0.01;
//     k_msleep(1);
// //    adData size is number of ADC chanal + size of time in doubleWords   
//     while(1) 
//     {
//         if (counter < 0.001)
//         {
//             counter += 3000;
//             grn->toggle();
//         }
//         else if (counter > 1)
//             counter /= 1.001;     
//         else 
//         {
//             counter *= counter;
//             counter -= 0.00000001;            
//         }
//         k_msleep(1);
//     }
// }

int main(void)
{
    int ret;
    //We’ll quickly copy the holding registers here
    ctlHR  regHCtl;
    uint16_t  autoClbT;
    GPO* yellow = getYellowLED();
    GPO* currCtl = getHSCurrCtlPin();
    currCtl->setOff();//Hall sensors current BypassOff current tosensor ON ()
    k_msleep(100);
    k_tid_t adc_tid = k_thread_create(&adc_thread_data,
                                          adc_thread_stack,
                                          K_THREAD_STACK_SIZEOF(adc_thread_stack),
										  adc_thread_entry,
                                          NULL, NULL, NULL,
                                          ADC_THREAD_PRIORITY,
                                          0,
                                          K_NO_WAIT); // Старт немедленно

    if (adc_tid)
        printk("adc thread created.\n");

    printk("--1AC16-V18 ADCch in uV to Eht type '_ <your_string>'in terminal.\n");
    printk("System started. type '_ <your_string>'in terminal.\n");
    printk("Type '_ <your_string>'in terminal.\n");
    k_msleep(100);
    Console* cnsl = getConsole();
    cnsl->printVersion();
    cnsl->printNews();
    cnsl->printMenu();

    modbus_start();
    while(isListen() == false)
        k_msleep(20);

    AdcSequencer* adSqr = getAdcSequencer();


    // k_tid_t bkg_tid = k_thread_create(&bkg_thread_data,
    //                                       bkg_thread_stack,
    //                                       K_THREAD_STACK_SIZEOF(bkg_thread_stack),
	// 									  bkg_thread_entry,
    //                                       NULL, NULL, NULL,
    //                                       BKG_THREAD_PRIORITY,
    //                                       0,
    //                                       K_NO_WAIT); // Старт немедленно

    // if (bkg_tid)
    //     printk("backGround thread created.\n");
    uint8_t adChOn = 0xf, adChPrev = 0xf;
    bool hsCurr = true, hsCurrPrev = true;
    
    uint32_t addrCnt = 0;
    double probeDataRd, probeDataWr = 1.01;
    AbstractMem* extM = getProbeEEprom();
    int retCode;
 
    while(true)
    {           
        yellow->setOn();
        retCode = extM->read(addrCnt, &probeDataRd);
        printk("-ret = %d; Addr = %d; dataRd%f;\n", retCode, addrCnt, probeDataRd);
        retCode = extM->write(addrCnt, probeDataWr);
        printk("+ret = %d; Addr = %d; dataWr%f;\n", retCode, addrCnt, probeDataWr);
        retCode = extM->read(addrCnt, &probeDataRd);
        printk("=ret = %d; Addr = %d; dataRd%f;\n", retCode, addrCnt, probeDataRd);
        printk("================================================\n");
        printk("\n");
        addrCnt += 64;
        if (addrCnt > 192)
            addrCnt = 0;
        probeDataWr += 1.0001;            

        k_msleep(1000);
        yellow->setOff();
        k_msleep(400);
        
        // autoClbT =  clbTimeRd(); //==uncomment for autoclb
        // adSqr->autoClbSetT(autoClbT);
        regHCtl.word = getControlHR();
        adChOn = regHCtl.word & 0xf;
        if(adChOn != adChPrev)
        {
            adChPrev = adChOn;
            adSqr->switchCnanns(adChOn);
        }
        //printk("ctlRg=%d -- ", regHCtl.word);
        hsCurr = ((regHCtl.word & 0x10)==0)? false : true;
        if(hsCurr != hsCurrPrev)
        {
            hsCurrPrev = hsCurr;
            currCtl->set(!hsCurr);
        }
        if(regHCtl.b.startClb != 0)
        {
             adSqr->calibrateStart();
             while(adSqr->isClbDone() == false)                             
                 k_msleep(20);                  
             regHCtl.word = getControlHR();//to get the correct value
             regHCtl.b.startClb = 0;
             setControlHR(regHCtl.word);
        }  
        // (regHCtl.b.clbAutoEn == 0)? adSqr->autoClbDisable() : adSqr->autoClbEnable(); //==uncomment for autoclb
        //printk("=%d \n", regHCtl.word);
             
    }
    return 0;
}

//#define MB_THREAD_STACK_SIZE 2048
// #define MB_THREAD_PRIORITY 1

// static struct k_mutex adc_data_mutex;

// LOG_MODULE_REGISTER(main, LOG_LEVEL_INF);

// #define MODBUS_H_REGS_COUNT 10
// #define MODBUS_IN_REGS_COUNT 16
// static uint16_t holding_regs[MODBUS_H_REGS_COUNT] = {0, 11, 22, 33, 44, 55, 66, 77, 88, 99};
// static uint16_t input_regs[MODBUS_IN_REGS_COUNT] = {0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15};

// #define MODBUS_TCP_MAX_ADU_SIZE 260
// static uint8_t mrx_buf[MODBUS_TCP_MAX_ADU_SIZE];
// static uint8_t mtx_buf[MODBUS_TCP_MAX_ADU_SIZE];
// /* Глобальная переменная для хранения дескриптора текущего активного TCP-клиента */
// static int active_client_fd = -1;
// /* 1. Коллбеки чтения/записи регистров */
// static int holding_reg_rd_cb(uint16_t addr, uint16_t *reg)
// {
//     if (addr >= MODBUS_H_REGS_COUNT) { return -EINVAL; }
//     *reg = holding_regs[addr];
//     LOG_INF("Modbus Read: Reg[%d] = %d", addr, *reg);
//     return 0;
// }

// static int holding_reg_wr_cb(uint16_t addr, uint16_t reg)
// {
//     if (addr >= MODBUS_H_REGS_COUNT) { return -EINVAL; }
//     holding_regs[addr] = reg;
//     LOG_INF("Modbus Write: Reg[%d] -> %d", addr, reg);
//     return 0;
// }

// static int input_reg_rd_cb(uint16_t addr, uint16_t *reg)
// {
//     if (addr >= MODBUS_IN_REGS_COUNT) { return -EINVAL; }
//     k_mutex_lock(&adc_data_mutex, K_FOREVER);
//     *reg = input_regs[addr];
//     k_mutex_unlock(&adc_data_mutex);      
//     LOG_INF("Modbus inpReg Read: Reg[%d] = %d", addr, *reg);
//     return 0;
// }

// static struct modbus_user_callbacks mbs_cbs = {
//     .input_reg_rd =   input_reg_rd_cb,
//     .holding_reg_rd = holding_reg_rd_cb,
//     .holding_reg_wr = holding_reg_wr_cb,
// };

// /* 2. КЛЮЧЕВОЙ КОЛЛБЕК: Сюда сервер Zephyr отдает готовый ответный пакет Modbus TCP */
// static int modbus_raw_tx_callback(int iface, const struct modbus_adu *adu, void *user_data)
// //static int modbus_raw_tx_callback(const int iface, const struct modbus_adu *adu)
// {
//     if (active_client_fd < 0) {
//         return -ENOTCONN;
//     }

//     /* Собираем заголовок MBAP ответа прямо в буфер отправки */
//     modbus_raw_put_header(adu, mtx_buf);
    
//     /* Дописываем Unit ID, Function Code и данные */
//     mtx_buf[6] = adu->unit_id;
//     mtx_buf[7] = adu->fc;
    
//     if (adu->length > 0) {
//         memcpy(&mtx_buf[8], adu->data, adu->length);
//     }

//     /* Итоговый размер: 7 байт MBAP/UnitID + 1 байт FC + длина данных */
//     size_t tx_len = 7 + 1 + adu->length;

//     /* Отправляем сформированный сервером Modbus ответ обратно в TCP-сокет */
//     int bytes_sent = send(active_client_fd, mtx_buf, tx_len, 0);
//     if (bytes_sent < 0) {
//         LOG_ERR("Failed to send Modbus TCP response (errno %d)", errno);
//         return -EIO;
//     }
//     return 0;
// }

// void mb_thread_entry(void *arg1, void *arg2, void *arg3)
// {
//     LOG_INF("Starting Modbus TCP Application...");
//     GPO* red = getRedLED();
//     struct modbus_iface_param param = {
//         .mode = MODBUS_MODE_RAW, 
//         .server = { 
//             .user_cb = &mbs_cbs, 
//             .unit_id = 1 
//         },
//         /* Инициализируем объединение (union) через структуру rawcb */
//         .rawcb = {
//             .raw_tx_cb = modbus_raw_tx_callback /* Перехватчик ответа сервера */
//         }
//     };
//     int ctx_num = modbus_init_server(0, param);
//     if (ctx_num < 0) 
//     {
//         LOG_ERR("Failed to init Modbus backend (err %d)", ctx_num);
//         return;
//     }
//     /* === СОЗДАЕМ TCP СЕРВЕР НА ПОРТУ 502 === */
//     int server_fd = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
//     if (server_fd < 0) {
//         LOG_ERR("Failed to create socket! (%d)", errno);
//         return;
//     }

//     struct sockaddr_in bind_addr;// = {
//     //     .sin_family = AF_INET,
//     //     .sin_port = htons(502),
//     //     .sin_addr.s_addr = INADDR_ANY,
//     // };            
//     bind_addr.sin_family = AF_INET;
//     bind_addr.sin_port = htons(502);
//     bind_addr.sin_addr.s_addr = INADDR_ANY; // Теперь это корректное C++ присвоение

//     if (bind(server_fd, (struct sockaddr *)&bind_addr, sizeof(bind_addr)) < 0) {
//         LOG_ERR("Bind failed! (%d)", errno);
//         close(server_fd);
//         return;
//     }
//     if (listen(server_fd, 1) < 0)
//     {
//         LOG_ERR("Listen failed! (%d)", errno);
//         close(server_fd);
//         return;
//     }
//     LOG_INF("Modbus TCP Server listen port 502...");
//     while (1) 
//     {
//         struct sockaddr_in client_addr;
//         socklen_t client_addr_len = sizeof(client_addr);
        
//         int client_fd = accept(server_fd, (struct sockaddr *)&client_addr, &client_addr_len);
//         if (client_fd < 0) {
//             k_sleep(K_MSEC(10));
//             continue;
//         }
//         LOG_INF("QModMaster has connected to socket");     
//         /* Сохраняем дескриптор сокета, чтобы коллбек отправки знал, куда слать данные */
//         active_client_fd = client_fd;

//         while (1) 
//         {
//             holding_regs[0]++; 
//             int rc = recv(client_fd, mrx_buf, sizeof(mrx_buf), 0);
//             if (rc <= 0)
//             {
//                 LOG_INF("Master has disconnected");
//                 break;               
//             }
//             if (rc < 8) 
//                 continue;
//             holding_regs[1]++; 
//             struct modbus_adu adu;            
//             /* Разбираем входящий заголовок MBAP (первые 7 байт) */
//             modbus_raw_get_header(&adu, mrx_buf);           
//             /* Назначаем Unit ID (индекс 6) и Function Code (индекс 7) */
//             adu.unit_id = mrx_buf[6]; 
//             adu.fc = mrx_buf[7];
//             red->toggle();           
//             /* Длина PDU данных — всё, что идет после Function Code */
//             adu.length = rc - 8; 
            
//             /* Копируем чистые данные PDU во внутренний массив структуры adu */
//             if (adu.length <= sizeof(adu.data)) 
//             {
//                 if (adu.length > 0)
//                 {
//                     memcpy(adu.data, &mrx_buf[8], adu.length);
//                     holding_regs[2] += 2; 
//                 }
//             } 
//             else 
//                 continue;
//             /* ВЫЗОВ ИСПРАВЛЕН: Передаем СТРОГО 2 аргумента согласно сигнатуре Zephyr 3.7.1 */
//             /* Функция вернет 0, выполнит holding_reg_rd_cb и автоматически вызовет modbus_raw_tx_callback */
//             int err = modbus_raw_submit_rx(0, &adu);
//             if (err != 0) 
//                 LOG_ERR("Error submitting raw ADU: %d", err);
//         }      
//         close(client_fd);
//         active_client_fd = -1;
//     }   
//     close(server_fd);
// }

// K_THREAD_STACK_DEFINE(mb_thread_stack, MB_THREAD_STACK_SIZE);
// static struct k_thread mb_thread_data;


//==main()
//{
//
   // k_tid_t mb_tid = k_thread_create(&mb_thread_data,
    //                                     mb_thread_stack,
    //                                     K_THREAD_STACK_SIZEOF(mb_thread_stack),
    //                                     mb_thread_entry,
    //                                     NULL, NULL, NULL,
    //                                     MB_THREAD_PRIORITY,
    //                                     0,
    //                                     K_NO_WAIT); // Старт немедленно

    // if (mb_tid)
    //     printk("ModB thread created.\n");

//}
