// src/adc/adc_sequencer.cpp
#include "adc_sequencer.hpp"
#include <zephyr/logging/log.h>
#include <zephyr/sys/printk.h>
#include "board_devs.hpp"
#include "mbs.hpp"
#define SHIFT_COMPENSATION
//#define  SINGLE_CHAN_ACQ  HALL_SENS_L
//#define  SINGLE_CHAN_ACQ  HALL_CURRENT
//#define  SINGLE_CHAN_ACQ  TEMPERATURE

//static struct k_mutex adc_rd;
struct k_spinlock AdcSequencer::adc_lock;



double AdcSequencer::getVRef()
{
    return vReference;
} //in uV
void  AdcSequencer::setVRef(double uV)
{
    if(eeMem->write(BRD_ADDR_VREF, uV) == sizeof(double)) 
    {
        vReference = uV; 
    }
    calibrateStart();
}

AdcSequencer::AdcSequencer(const struct gpio_dt_spec* dR) : adDataRdy(dR),
isCalibrateDone(true), isRunning (false)
{
  //  gpio_pin_configure_dt(&ctrl->adDtRdy, GPIO_INPUT);
  //  gpio_pin_interrupt_configure_dt(&ctrl->adDtRdy, GPIO_INT_EDGE_TO_ACTIVE);
    isRunning = false; // Обязательно инициализируем!
    tm = getBrdTime();
//    k_mutex_init(&adc_rd); 
    sampleTime = tm->getTime();
    for (int chan = 0; chan < ACQ_CHAN_NUM; ++chan)
    {
        chanSet[chan] = nullptr;
//        acqData[chan] = 123.456f;
    }
    eeMem  = getBrdEEprom();
    double temp;
    int res = eeMem->read(BRD_ADDR_VREF, &temp);
    if(res == sizeof(double) && (temp > MIN_REF_V) && (temp < MAX_REF_V))
        vReference = temp;
    else        
        vReference = 400000.0;
    onChann = 0xFF;// All ADC channels will be polled.
}    

bool AdcSequencer::isClbDone()
{
    return isCalibrateDone;
}
void AdcSequencer::addChan(AbstractADC* chan, unsigned char chNum, uint32_t scale, int32_t sensSh, double sensX)
{
    if (chNum < ACQ_CHAN_NUM)
    {
        chanSet[chNum] = chan;
        chScaleFactor[chNum] = scale; 
        shift_inQ[chNum] = 0;
        uVperQuant[chNum] = 0.1;//
        sensorShift[chNum] = sensSh;
        sensorScale[chNum] = sensX;
    }
}

void AdcSequencer::start() 
{
    if (isRunning) return;

    // 1. Инициализируем семафор и коллбэк ОДИН раз для всего секвенсора
    k_sem_init(&drdySem, 0, 1);
    
    // Берем пин прерывания (его можно передать в секвенсор или взять из board_devices)
    //const struct gpio_dt_spec* drdyPin = &chanSet[0]->getDrdySpec(); // или любой другой способ получить спецификацию пина PB15
    gpio_pin_configure_dt(adDataRdy, GPIO_INPUT);
    gpio_init_callback(&drdyCbData, AdcSequencer::drdyGpioCallbackThunk, BIT(adDataRdy->pin));
    gpio_add_callback(adDataRdy->port, &drdyCbData);
    gpio_pin_interrupt_configure_dt(adDataRdy, GPIO_INT_EDGE_TO_ACTIVE);
 
    // 2. Запускаем поток
    // k_thread_create(&threadData,
    //             threadStack,
    //             K_KERNEL_STACK_SIZEOF(threadStack),
    //             AdcSequencer::threadEntryThunk, 
    //             this,                           
    //             nullptr, nullptr,               
    //             K_PRIO_COOP(5),                 
    //             0,
    //             K_NO_WAIT);
    //clbRequest = true;
    k_thread_create(&threadData,
                threadStack,
                K_KERNEL_STACK_SIZEOF(threadStack),
                AdcSequencer::threadEntryThunk, 
                this, nullptr, nullptr,               
                K_PRIO_PREEMPT(5), // <-- ИСПРАВЛЕНО: Теперь поток вытесняемый!
                0,
                K_NO_WAIT);



    isRunning = true;
}

extern "C" void AdcSequencer::drdyGpioCallbackThunk(const struct device *port, 
                                                    struct gpio_callback *cb, 
                                                    uint32_t pins) 
{   
    AdcSequencer* instance = CONTAINER_OF(cb, AdcSequencer, drdyCbData);
    
    k_sem_give(&instance->drdySem);
} 

void AdcSequencer::threadEntryThunk(void *p1, void *p2, void *p3)
{
    AdcSequencer* instance = static_cast<AdcSequencer*>(p1);  
    instance->threadLoop();
}

void AdcSequencer::calibrateStart()
{
    isCalibrateDone = false;
    clbRequest = true;
}


void AdcSequencer::acq()

{
    int32_t summ;
    int err;
    int count;
    AbstractADC* currChan;

 //   static int cnt = 0;
    for(int n = 0; n < 1000; ++n)
    {
        for (int ch = HALL_SENS_L;  ch <= TEMPERATURE; ++ch)
        {
            #ifdef SINGLE_CHAN_ACQ
            ch = SINGLE_CHAN_ACQ;
            #endif
            currChan = chanSet[ch];
            if (  (currChan != nullptr) && ( (onChann & (1 << ch)) != 0)  )
            {
                currChan->start(); 
                k_msleep(5);  
                for(int i = 0; i < TRASH_SAMPLE_NUM; ++i)
                {
                //  while(gpio_pin_get_dt(adDataRdy) == 0)
                // {                    
                // }
                    // sequencer goo to sleep and wait negative front from PB15
                    err = k_sem_take(&drdySem, K_MSEC(200));
                    // // We remove the callback to avoid processing interrupts from the MISO SPI fronts 
                    gpio_remove_callback(adDataRdy->port, &drdyCbData);
                    if (err == 0)              // 3. Сигнал DRDY прилетел! Говорим каналу вычитать данные по SPI
                        summ = currChan->getQuants();
                        //k_msleep(20);
                    k_sem_reset(&drdySem);    
                    gpio_add_callback(adDataRdy->port, &drdyCbData);                
                }
                count = 0;
                summ = 0;
                for(int i = 0; i < SAMPLES_PER_ACQ; ++i)
                {
                    // sequencer goo to sleep and wait negative front from PB15
                    err = k_sem_take(&drdySem, K_MSEC(200));
                    // We remove the callback to avoid processing interrupts from the MISO SPI fronts 
                //    gpio_remove_callback(adDataRdy->port, &drdyCbData);
                    if (err == 0)
                    // while(gpio_pin_get_dt(adDataRdy) == 0)
                    // {
                    // }
                    {              // DRDY! SPI read
                        summ  += currChan->getQuants();// - shift_inQ[ch];
                        #ifdef SHIFT_COMPENSATION 
                        summ -= shift_inQ[ch];
                        #endif
                        ++count;
                    //    k_msleep(20);
                    }                
                    k_sem_reset(&drdySem);    
                    gpio_add_callback(adDataRdy->port, &drdyCbData);
                }
                currChan->stop();
                cnvNum[ch] = count;
                cnvSumm[ch] = summ;
                // k_mutex_lock(&adc_rd, K_FOREVER); 
                // if(count > 0)
                // {
                //    tempVal = uVperQuant[ch]*(static_cast<double>(summ)/static_cast<double>(count));
                //    tempVal -= static_cast<double>(sensorShift[ch]);
                //     tempVal *= sensorScale[ch];
                //     acqData[ch] = static_cast<int32_t>(tempVal);
                // }
                // // else 
                // //     printk("OOPS!!: no valid samples\n"); 
                // k_mutex_unlock(&adc_rd);                
            }
    //        k_msleep(10000);
        }
}    
}


void AdcSequencer::getClbData(double* uVPerQ)
{
    for(int ch = HALL_SENS_L; ch < CLB_NULL; ++ch)
        uVPerQ[ch] = uVperQuant[ch];
}

void AdcSequencer::clbProc()
{
    printk("calibration:");
    double tempVal;
    int32_t summ;
    int err;
    int count;
    int32_t acqData[ACQ_CHAN_NUM - CLB_NULL];
    for (int ch = CLB_NULL; ch < ACQ_CHAN_NUM; ++ch)
    {
        AbstractADC* currChan = chanSet[ch];
        if (currChan != nullptr)
        {
            currChan->start();   
            for(int i = 0; i < TRASH_SAMPLE_NUM; ++i)
            {
                // 2. Секвенсор засыпает на СВОЕМ семафоре и ждет физический спад от PB15
                err = k_sem_take(&drdySem, K_MSEC(200));
                // ПЕРЕД чтением по SPI временно удаляем наш коллбэк из обработки
                gpio_remove_callback(adDataRdy->port, &drdyCbData);
                if (err == 0)              // 3. Сигнал DRDY прилетел! Говорим каналу вычитать данные по SPI
                    summ = currChan->getQuants();
                k_sem_reset(&drdySem);    
                gpio_add_callback(adDataRdy->port, &drdyCbData);
            }
            count = 0;
            summ = 0;
            for(int i = 0; i < SAMPLES_PER_ACQ; ++i)
            {
                // 2. Секвенсор засыпает на СВОЕМ семафоре и ждет физический спад от PB15
                err = k_sem_take(&drdySem, K_MSEC(200));
                // ПЕРЕД чтением по SPI временно удаляем наш коллбэк из обработки
                gpio_remove_callback(adDataRdy->port, &drdyCbData);
                if (err == 0)
                {              // 3. Сигнал DRDY прилетел! Говорим каналу вычитать данные по SPI
                    summ += currChan->getQuants();
                    ++count;
                }
                k_sem_reset(&drdySem);    
                gpio_add_callback(adDataRdy->port, &drdyCbData);
            }
            currChan->stop();
            if(count > 0)
            {
                acqData[ch - CLB_NULL] = summ/count;
//                printk("ch%d=%d - %d; c=%d", ch, acqData[ch], tempVal, count);
            }
            else 
                printk("OOPS!!: no valid samples, ch %d\n", ch); 
        }
    }
    double tempDeltaQ = (vReference * 2.0 )/ static_cast<double>(acqData[CLB_PLUS - CLB_NULL] - acqData[CLB_MINUS - CLB_NULL]);
    for (int ch = HALL_SENS_L; ch < CLB_NULL; ++ch)
    {
        shift_inQ[ch] = acqData[0]/chScaleFactor[ch];//
        //vReference = 500000uV - voltage from mux calibration chanel
        uVperQuant[ch] =  tempDeltaQ * static_cast<double>(chScaleFactor[ch]);
    }
    // shift_inQ[HALL_SENS_L] = -555;
    // shift_inQ[HALL_SENS_R] = -764;
    // shift_inQ[HALL_CURRENT] = 928;
    // uVperQuant[HALL_SENS_L] = -416642.0/static_cast<double>(-5592802 - shift_inQ[HALL_SENS_L]); 
    // uVperQuant[HALL_SENS_R] = -416642.0/static_cast<double>(-5593212 - shift_inQ[HALL_SENS_R]);

    // shift_inQ[HALL_SENS_L] = -2890;
    // //shift_inQ[HALL_SENS_L] = 54284;
    // shift_inQ[HALL_SENS_R] = -2756;
    shift_inQ[HALL_SENS_L] = -2829;
    shift_inQ[HALL_SENS_R] = -2767;

    shift_inQ[HALL_CURRENT] = -2388;
    shift_inQ[TEMPERATURE] = -2247;

    uVperQuant[HALL_SENS_L] = (989425.0+989440.0 + 40.0)/(13281556.9);
    uVperQuant[HALL_SENS_R] = (989425.0+989440.0 +40.0)/(13281622.03);


   // uVperQuant[HALL_SENS_L] = 1168310.0/(-7844204.8-static_cast<double>(shift_inQ[HALL_SENS_L]));
    //uVperQuant[HALL_SENS_R] = 1168310.0/(-7844146.8-static_cast<double>(shift_inQ[HALL_SENS_R]));
 
    // uVperQuant[HALL_SENS_L] = 1046625.0/(7021932.62-static_cast<double>(shift_inQ[HALL_SENS_L]));
    // uVperQuant[HALL_SENS_L] = 1045933.0/(7017656.93-static_cast<double>(shift_inQ[HALL_SENS_R]));
    uVperQuant[HALL_CURRENT] = 420305.0/(2818640.224-static_cast<double>(shift_inQ[HALL_CURRENT]));
    uVperQuant[TEMPERATURE] = 1001090.0/(7388108.1524-static_cast<double>(shift_inQ[TEMPERATURE]));

  
   // shift_inQ[HALL_CURRENT] = 928;
  // uVperQuant[HALL_SENS_L] = -416670.0/static_cast<double>(-5591405 - shift_inQ[HALL_SENS_L]);//   // -5548204
   //uVperQuant[HALL_SENS_L] = -416670.0/static_cast<double>(-5548204 - shift_inQ[HALL_SENS_L]);
   
    //uVperQuant[HALL_SENS_R] = -416670.0/static_cast<double>(-5591446 - shift_inQ[HALL_SENS_R]);

    printk(" zero shift is %d==%d\n", acqData[0], (acqData[CLB_PLUS - CLB_NULL] + acqData[CLB_MINUS - CLB_NULL])/2);
    printk("%d quants per 1V\n", acqData[CLB_PLUS - CLB_NULL] - acqData[CLB_MINUS - CLB_NULL]);
    setStatRgClbBit();
    isCalibrateDone = true;
}


void AdcSequencer::threadLoop()
{
    static const unsigned int SAMPLES_PER_CYCLE = (TRASH_SAMPLE_NUM + SAMPLES_PER_ACQ)*CLB_NULL;

 //   acq();
 //   sampleTime = tm->getTime();
    k_msleep(200);
    clbRequest = false;
    clbProc();
    k_msleep(5); 
    clbRequest = false;
    clbProc();
    k_msleep(5); 
    clbRequest = false;
    clbProc();
    k_msleep(5);
    clbRequest = false;
    clbProc();
    k_msleep(5); 
    clbRequest = false;
    clbProc();
    k_msleep(5); 
    clbRequest = false;
    clbProc();
    k_msleep(5);
    clbRequest = false;
    while (true)
    {          
        for (acqCycCnt = (autoClbTsec * 100)/SAMPLES_PER_CYCLE; acqCycCnt > 0; --acqCycCnt) 
        {
            acq();
            sampleTime = tm->getTime();
            if (clbRequest)
            {
                clbRequest = false;
                clbProc();
                break;
            }            
        }               
        if(autoClbEn && !clbRequest)            
            clbProc();
 //       k_msleep(20);            
    }
 }

void  AdcSequencer::getQ(int32_t* dataOut)
{
    k_spinlock_key_t key;
    int summ, nums;
    double tmSumm, tmN;
    for (int ch = 0; ch < ACQ_CHAN_NUM; ++ch)
    {
        if(cnvNum[ch] > 0)
        {
            key = k_spin_lock(&adc_lock);
            summ = cnvSumm[ch];
            nums = cnvNum[ch];
            k_spin_unlock(&adc_lock, key);
            tmSumm = static_cast<double>(summ);
            tmN = static_cast<double>(nums);
//            tmSumm *= uVperQuant[ch];//*(static_cast<double>(cnvSumm[ch])/static_cast<double>(cnvNum[ch]));
            tmSumm /= tmN;
            // tmSumm -= static_cast<double>(sensorShift[ch]);
            // tmSumm *= sensorScale[ch];
            dataOut[ch] = static_cast<int32_t>(tmSumm);
        }
        else
            dataOut[ch] = 12345678;
    }
}
void  AdcSequencer::uV2mGs(int32_t *adData)
{
    static const double POS_18000MG = 18012480;
    static const double UV_POS_18000L = 365168.557;        
    static const double UV_POS_2_MGSL = 49.17106; //mGs vs uV
    static const double UV_POS_18000R = 368827.1737;        
    static const double UV_POS_2_MGSR = 48.68507; //mGs vs uV

    static const double NEG_18000MG = -18013320;
    static const double UV_NEG_18000L = -365187.4303;       
    static const double UV_NEG_2_MGSL = 49.16752;//mGs vs uV
    static const double UV_NEG_18000R = -368926.9877;        
    static const double UV_NEG_2_MGSR = 48.67458;//mGs vs uV

    double iCorr = 2100000.0/(static_cast<double>(adData[HALL_CURRENT])); 
    double uVLnorm = iCorr * static_cast<double>(adData[HALL_SENS_L]);
    double uVRnorm = iCorr * static_cast<double>(adData[HALL_SENS_R]); 
    double mGsL, mGsR;

    // 
    if (adData[HALL_SENS_L] > 0)
        mGsL = (uVLnorm - UV_POS_18000L)*UV_POS_2_MGSL + POS_18000MG;
     else
        mGsL = (uVLnorm - UV_NEG_18000L)*UV_NEG_2_MGSL + NEG_18000MG;
    if (adData[HALL_SENS_R] > 0)  
        mGsR = (uVRnorm - UV_POS_18000R)*UV_POS_2_MGSR + POS_18000MG;
    else
        mGsR = (uVRnorm - UV_NEG_18000R)*UV_NEG_2_MGSR + NEG_18000MG;

    adData[HALL_SENS_L] = static_cast<int32_t>(mGsL);
    adData[HALL_SENS_R] = static_cast<int32_t>(mGsR);
}

void AdcSequencer::getUVData(int32_t* dataOut)
{

    k_spinlock_key_t key;
    int summ, nums;
    double tmSumm, tmN;
 //   double tempVal; 
 //   double tempCnt;
    for (int ch = HALL_SENS_L; ch <= TEMPERATURE; ++ch)
        if(cnvNum[ch] > 0)
        {
            key = k_spin_lock(&adc_lock);
            summ = cnvSumm[ch];
            nums = cnvNum[ch];
            k_spin_unlock(&adc_lock, key);
            tmSumm = static_cast<double>(summ);
            tmN = static_cast<double>(nums);

            tmSumm *= uVperQuant[ch];//*(static_cast<double>(cnvSumm[ch])/static_cast<double>(cnvNum[ch]));
            tmSumm /= tmN;
           // tmSumm -= static_cast<double>(sensorShift[ch]);
            //            tmSumm *= sensorScale[ch];
            dataOut[ch] = static_cast<int32_t>(tmSumm);
        //            summ = static_cast<int32_t>(tmSumm);
        //           key = k_spin_lock(&adc_lock);
        //           acqData[ch] = summ;
        //           k_spin_unlock(&adc_lock, key);
        }

}


void AdcSequencer::getData  (int32_t* dataOut, unsigned char startCh, unsigned char endCh)
{
    k_spinlock_key_t key;
    int summ, nums;
    double tmSumm, tmN;
 //   double tempVal; 
 //   double tempCnt;
    for (int ch = startCh; ch <= endCh; ++ch)
    {
        if(cnvNum[ch] > 0)
        {
            key = k_spin_lock(&adc_lock);
            summ = cnvSumm[ch];
            nums = cnvNum[ch];
            k_spin_unlock(&adc_lock, key);
            tmSumm = static_cast<double>(summ);
            tmN = static_cast<double>(nums);

            tmSumm *= uVperQuant[ch];//*(static_cast<double>(cnvSumm[ch])/static_cast<double>(cnvNum[ch]));
            tmSumm /= tmN;
            tmSumm -= static_cast<double>(sensorShift[ch]);
            tmSumm *= sensorScale[ch];
            dataOut[ch] = static_cast<int32_t>(tmSumm);
//            summ = static_cast<int32_t>(tmSumm);
 //           key = k_spin_lock(&adc_lock);
 //           acqData[ch] = summ;
 //           k_spin_unlock(&adc_lock, key);
        }
    }
    if (  ((startCh <= HALL_SENS_L) && (endCh >= TEMPERATURE)) &&  (dataOut[HALL_CURRENT] != 0) )
        uV2mGs(dataOut);
//        dataOut[ch] = acqData[ch];
}

/////////       

 // = k_spin_lock(&adc_lock);
 //   mSec64 = currentTime;
 //   k_spin_unlock(&adc_lock, key);

//////////////
    // for (int ch = startCh; ch <= endCh; ++ch)
    // {
    //     if(cnvNum[ch] > 0)
    //     {
    //         key = k_spin_lock(&adc_lock);
    //         tempVal = (static_cast<double>(cnvSumm[ch]);
    //         trmpCnt = static_cast<double>(cnvNum[ch]);
    //         k_mutex_lock(&adc_rd, K_FOREVER);
    //         tempVal = uVperQuant[ch]*(static_cast<double>(cnvSumm[ch])/static_cast<double>(cnvNum[ch]));
    //         k_mutex_unlock(&adc_rd); 
    //         tempVal -= static_cast<double>(sensorShift[ch]);
    //         tempVal *= sensorScale[ch];
    //         k_mutex_lock(&adc_rd, K_FOREVER);
    //         acqData[ch] = static_cast<int32_t>(tempVal);
    //         k_mutex_unlock(&adc_rd);
    //     }
    //     dataOut[ch] = acqData[ch];
    // }
//

void AdcSequencer::getAllData  (int32_t* dataOut) 
{
   getData(dataOut, 0, ACQ_CHAN_NUM - 1); 
}

int64_t AdcSequencer::getDataT  (int32_t* dataOut, unsigned char startCh, unsigned char endCh)
{
    k_spinlock_key_t key;
    int64_t ret;
    getData (dataOut, startCh, endCh);
    key = k_spin_lock(&adc_lock);
    ret = sampleTime;
    k_spin_unlock(&adc_lock, key);
    return ret;
}

// int64_t AdcSequencer::getAllDataT  (int32_t* dataOut) 
// {
//    return getDataT(dataOut, 0, ACQ_CHAN_NUM - 1); 
// }


void AdcSequencer::autoClbEnable()
{
    autoClbEn = true;
}

void AdcSequencer::autoClbDisable()
{
    autoClbEn = false;
}

void AdcSequencer::autoClbSetT(unsigned int sec)
{
    autoClbTsec = sec;
}

unsigned int AdcSequencer::autoClbGetT()
{
    return autoClbTsec;
}

void AdcSequencer::switchCnanns(uint8_t onChMask)
{
    onChann = onChMask;
}

uint8_t AdcSequencer::whoWork()
{
   return onChann;
}