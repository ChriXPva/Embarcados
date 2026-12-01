#include "display_ui.h"
#include "keyboard.h"

static LiquidCrystal_I2C lcd(0x27, 16, 2); // Endereço I2C do display LCD 16x2
static volatile bool displayDesligado = false;

void initDisplay(void *pvParameters) {
    displayDesligado = false;
    lcd.init();
    lcd.backlight();
    lcd.setCursor(0, 0);
    lcd.print("INICIALIZANDO...");
    vTaskDelay(pdMS_TO_TICKS(500));
    lcd.clear();
    lcd.setCursor(0, 0);

    for (int j = 0; j < 2; j++) {
        for (int i = 0; i <= 15; i++) {
            lcd.print(".");
            vTaskDelay(pdMS_TO_TICKS(100));
        }
        lcd.clear();
        lcd.setCursor(0, 1);
    }
    xEventGroupSetBits(xInitEventGroup, BIT_INIT_DISPLAY);
    vTaskDelay(pdMS_TO_TICKS(500));
    vTaskDelete(NULL); // Finaliza a task após a inicialização
}

void atualizarDisplay(const char* linha1, const char* linha2) {
    if (filaDisplay != NULL && !displayDesligado) {
        ComandoDisplay cmdDisplay;
        memset(&cmdDisplay, 0, sizeof(ComandoDisplay));
        
        strncpy(cmdDisplay.textoLinha1, linha1, sizeof(cmdDisplay.textoLinha1) - 1);
        strncpy(cmdDisplay.textoLinha2, linha2, sizeof(cmdDisplay.textoLinha2) - 1);
        
        xQueueSend(filaDisplay, &cmdDisplay, pdMS_TO_TICKS(1000));
    }
}

void desligarDisplay() {
    displayDesligado = true;
    if (filaDisplay != NULL) {
        xQueueReset(filaDisplay);
    }
    vTaskDelay(pdMS_TO_TICKS(50));
    lcd.clear();
    lcd.noBacklight();
    lcd.noDisplay();
}

void TaskLCD_UI(void *pvParameters) {
    ComandoDisplay cmd;

    // Só começa a escrever no LCD depois que initDisplay terminou. Se as duas tasks
    // escreverem ao mesmo tempo, os nibbles do modo 4 bits se intercalam, o HD44780
    // perde a sincronia e passa a mostrar caracteres estranhos ("hieróglifos").
    xEventGroupWaitBits(xInitEventGroup, BIT_INIT_DISPLAY, pdFALSE, pdTRUE, portMAX_DELAY);

    // Última tela desenhada, para restaurar depois de um reset do LCD
    char ultimaLinha1[17] = "";
    char ultimaLinha2[17] = "";

    for (;;) {
        if (xQueueReceive(filaDisplay, &cmd, portMAX_DELAY) == pdTRUE) {
            if (displayDesligado) continue;

            if (cmd.reinicializarLCD) {
                // Reinicia o HD44780 (reenvia a sequência de init do modo 4 bits),
                // o que elimina os "símbolos estranhos" causados por perda de sincronia.
                lcd.init();
                lcd.backlight();
            } else {
                memcpy(ultimaLinha1, cmd.textoLinha1, sizeof(ultimaLinha1));
                memcpy(ultimaLinha2, cmd.textoLinha2, sizeof(ultimaLinha2));
            }

            lcd.clear();
            lcd.setCursor(0, 0);
            lcd.print(ultimaLinha1);
            lcd.setCursor(0, 1);
            lcd.print(ultimaLinha2);
        }
    }
}

// Pede para a TaskLCD_UI reiniciar o LCD (é ela a única que mexe no display)
void reiniciarDisplay() {
    if (filaDisplay != NULL) {
        ComandoDisplay cmd;
        memset(&cmd, 0, sizeof(ComandoDisplay));
        cmd.reinicializarLCD = true;
        xQueueSend(filaDisplay, &cmd, pdMS_TO_TICKS(1000));
    }
}

void ligarDisplay() {
    displayDesligado = false;
    lcd.init();      // Garante que o barramento I2C e o controlador HD44780 reiniciem limpos
    lcd.display();
    lcd.backlight();
    lcd.clear();
}