/*
  Blink

  Turns an LED on for one second, then off for one second, repeatedly.

  Most Arduinos have an on-board LED you can control. On the UNO, MEGA and ZERO
  it is attached to digital pin 13, on MKR1000 on pin 6. LED_BUILTIN is set to
  the correct LED pin independent of which board is used.
  If you want to know what pin the on-board LED is connected to on your Arduino
  model, check the Technical Specs of your board at:
  https://www.arduino.cc/en/Main/Products

  modified 8 May 2014
  by Scott Fitzgerald
  modified 2 Sep 2016
  by Arturo Guadalupi
  modified 8 Sep 2016
  by Colby Newman

  This example code is in the public domain.

  https://www.arduino.cc/en/Tutorial/BuiltInExamples/Blink
*/
enum btn
{
  rly_reset = 0,
  on = 1,
  off = 2,
  confirm = 3,
  brightness_up = 4,
  brightness_down = 5,
  temp_up = 6,
  temp_down = 7,
  cycle = 8, //works 8
  nightlight = 9, //works 9
  group_a = 10, 
  group_b = 11,
  group_c = 12,
  confirm_hold = 13,
  group_a_hold = 14
};
int led = 13;                // the pin that the LED is atteched to
int sensor = 9;              // the pin that the sensor is atteched to
int sensor_aux = 10;              // the pin that the sensor is atteched to
int state = LOW;             // by default, no motion detected
int val = 0;
int val_aux = 0;                 // variable to store the sensor status
unsigned long starttime = 0;
unsigned long timeout = 120; // time in seconds before shutting off the lights when no activity is detected 
unsigned long dim_timeout = 60; // time in seconds before shutting off the lights when no activity is detected 
bool light_on = false;
bool light_dim = false;
bool bypass = false;
bool bypass_changed = false;
bool JP_mode = false;







// the setup function runs once when you press reset or power the board
void setup() {
  pinMode(9, INPUT);
  pinMode(led, OUTPUT);      // initalize LED as an output
  pinMode(sensor, INPUT);    // initialize sensor as an input
  pinMode(sensor_aux, INPUT);    // initialize sensor as an input
  pinMode(A0, INPUT_PULLUP);  // set pull-up on analog pin 0
  pinMode(A5, INPUT_PULLUP);  // set pull-up on analog pin 0

for (int thisPin = 2; thisPin < 9; thisPin++) {

    pinMode(thisPin, OUTPUT);

  }
          for (int thisPin = 2; thisPin < 9; thisPin++) {
            digitalWrite(thisPin, HIGH);
delay(500);
          digitalWrite(thisPin, LOW);
        }
        delay(1000);

        // we want to get the lights to a known state and the remote set to the correct group so we press some buttons:
  Serial.begin(115200);
  press_button(group_a);
  delay(1000);
  press_button(off);
}

// the loop function runs over and over again forever
void loop() {
  //Read the switch state and set the bool if it changed:
  if (bypass == false && (digitalRead(A0) == HIGH)) {
    bypass_changed = true;
  }
  //Read the read the bypass switch state:
  if (digitalRead(A0) == HIGH ){
    bypass = true;
    timeout = 3600;
    dim_timeout = 3000; 
    if(bypass_changed == true){ Serial.println("Bypass on");}
  }
  else {bypass = false;
  if(bypass_changed == true){Serial.println("Bypass off");}
  timeout = 120;
  dim_timeout = 60;

  // if the bypass switch is switched off then we turn off the lights imediatly 
    if (light_on == true && bypass_changed == true){

       press_button(confirm);
delay (300);
        press_button(off);
        light_on = false;
        bypass_changed = false;
        JP_mode = false;
        delay(5000);
  }
  }

// check if the JP button is pressed
 if ((digitalRead(A5) == LOW ) && (JP_mode == false)){
  JP_mode = true;
  press_button(nightlight);
  delay(300);
  press_button(temp_down);

  
 }




  //read in serial integers and pass them to the relays to manually press buttons:
  if(Serial.available() > 0)  {
   //  press_button = Serial.read(); // can be -1 if read error
     
       press_button(Serial.parseInt()); // can be -1 if read error
         //Serial.println();
  }


val = digitalRead(sensor);   // read sensor value
val_aux = digitalRead(sensor_aux);   // read sensor value
  if ((val == HIGH) or (val_aux == HIGH) ) {           // check if the sensor/s are HIGH
    digitalWrite(led, HIGH);   // turn LED ON
    delay(100);                // delay 100 milliseconds 
    
    if (state == LOW) {
      Serial.println("Motion detected!"); 
      Serial.print(val);
      Serial.print(",");
      Serial.println(val_aux);
      starttime = millis();
      state = HIGH;       // update variable state to HIGH
      if((light_on == false) && (light_dim == false)){
        press_button(on); 
        light_on = true;
        light_dim = false;
      }
        if((light_dim == true) && (JP_mode == false)){
        press_button(confirm); 
        light_on = true;
        light_dim = false;
      }

      
    }
  } 
  else {
      digitalWrite(led, LOW); // turn LED OFF
      delay(200);             // delay 200 milliseconds 
      
      if (state == HIGH){
        Serial.println("Motion stopped!");
        state = LOW;       // update variable state to LOW
    }
}
//Serial.println(timeout - ((millis() - starttime)) );
    if (((millis() - starttime) > (timeout * 1000)) && (light_on ==true)){

       press_button(confirm);
   
        delay(500);
        press_button(off);
        light_on = false;
        light_dim = false;
        JP_mode = false;
      }
    if (((millis() - starttime) > (dim_timeout * 1000)) && (light_dim == false) && (light_on == true)){
      if (JP_mode == false){
      press_button(nightlight);
      }
      light_dim = true;
      }



}



void press_button (int btn) {
  

switch (btn) {

 case rly_reset:
        for (int thisPin = 2; thisPin < 9; thisPin++) {

          digitalWrite(thisPin, LOW);
        }
 delay(300);
    break;
  case on:
 digitalWrite(4, HIGH);
 digitalWrite(5, HIGH);
 delay(300);
    break;
  case off:
 digitalWrite(4, HIGH);
 digitalWrite(6, HIGH);
 delay(300);    break;
  case confirm:
 digitalWrite(7, HIGH);
 digitalWrite(3, HIGH);
 delay(300);
  break;
  case brightness_up:
 digitalWrite(4, HIGH);
 digitalWrite(3, HIGH); 
 delay(300);
  break;
  case brightness_down:
 digitalWrite(3, HIGH);
 digitalWrite(8, HIGH);
 delay(300);
  break;
  case temp_up:
 digitalWrite(7, HIGH);
 digitalWrite(6, HIGH);
 delay(300);
  break;
  case temp_down:
 digitalWrite(7, HIGH);
 digitalWrite(5, HIGH);
 delay(5000);
  break;
  case cycle:
 digitalWrite(8, HIGH);
 digitalWrite(5, HIGH);
 delay(300);
  break;
 case nightlight:
 digitalWrite(6, HIGH);
 digitalWrite(8, HIGH);
 delay(300);
  break;
 case group_a:
 digitalWrite(2, HIGH);
 digitalWrite(3, HIGH);
 delay(300);
  break;
 case group_b:
 digitalWrite(2, HIGH);
 digitalWrite(5, HIGH);
 delay(300);
  break;
 case group_c:
 digitalWrite(2, HIGH);
 digitalWrite(6, HIGH);
 delay(300);
  break;
   case confirm_hold:
 digitalWrite(7, HIGH);
 digitalWrite(3, HIGH);
 delay(5000);
  break;
   case group_a_hold:
 digitalWrite(2, HIGH);
 digitalWrite(3, HIGH);
 delay(15000);
  break;



 default:

        // turn all the LEDs off:

        for (int thisPin = 2; thisPin < 9; thisPin++) {

          digitalWrite(thisPin, LOW);
        }
   break;
};

        // turn all the LEDs off:

        for (int thisPin = 2; thisPin < 9; thisPin++) {

          digitalWrite(thisPin, LOW);
        }
  }
