#include <stdio.h>
#include <stdlib.h>
#include <time.h>
#include <errno.h>
#include <pthread.h>
#include <semaphore.h>
#include <signal.h>
#include <unistd.h>
#include <sys/mman.h>
#include <fcntl.h>
#include <sys/wait.h>
#include <periphery/gpio.h>

#define VERSION "0.123456789ABCDEFGHI"
#define ERR(p) { fprintf(stderr, "%s@%s: ", __FILE__, __LINE__); perror(p); exit(42); }

const int LED_GPIOS[] = { 31, 30, 29, 28 }; //{ 27, 23, 25, 26 };
const int SW_GPIOS[]  = { 12, 13 }; 		//{ 18, 17 };
const int led_count = 4;
const int sw_count = 2;
static gpio_t* leds[4];
static gpio_t* sw[2];
const int debounce_wait_time_ms = 100;

static sem_t sem_child;
static int value = 0;

int shmfd;
struct shared_t {
	sem_t sem_debounce;
	int debounce_wait[2];
};
static struct shared_t* shared;
pid_t child_pid;
int do_poll = 1;

// Sleeps for 'millis' milliseconds
int msleep(int millis) {
	int res = 0;
	struct timespec out_time = { 0 };
	struct timespec sleep_time = {
		.tv_sec = millis / 1000,
		.tv_nsec = (millis % 1000) * 1000000
	};

	do {
		res = nanosleep(&sleep_time, &out_time);
		if (res == -1 && errno != EINTR) {
			return res;
		}
		else if (res) {
			res = 1;
			errno = 0;
		}
	} while (res);

	return 0;
}

// Initializes gpios
int gpio_init() {
	int i;

	// initialize leds
	for (i = 0; i < led_count; ++i) {
		leds[i] = gpio_new();
		if (!leds[i] || gpio_open(leds[i], "/dev/gpiochip0", LED_GPIOS[i], GPIO_DIR_OUT_LOW))
			return 2137;
	}

	// initialize switches
	for (i = 0; i < sw_count; ++i) {
		sw[i] = gpio_new();
		if (!sw[i] || gpio_open(sw[i], "/dev/gpiochip0", SW_GPIOS[i], GPIO_DIR_IN))
			return 420;
	}

	// set trigger edge for switches
	if(gpio_set_edge(sw[0], GPIO_EDGE_BOTH) || gpio_set_edge(sw[1], GPIO_EDGE_BOTH))
		return 1331;

	return 0;
}

// Deinitialize gpios
void gpio_deinit() {
	int i;

	// deinitialize leds
	for (i = 0; i < led_count; ++i) {
		gpio_close(leds[i]);
		gpio_free(leds[i]);
	}

	// deinitialize switches
	for (i = 0; i < sw_count; ++i) {
		gpio_close(sw[i]);
		gpio_free(sw[i]);
	}
}

// Dummy signal handler funcion
void signal_handler(int signal) { }

// Display value on leds in binary
int display_value() {
	int i;
	int res = 0;

	for (i = 0; i < led_count; i++) {
		res |= gpio_write(leds[i], value & (1<<i));
	}
	printf("Value: %d\n", value);

	return res;
}

// Debounce wait function; meant to be run on another thread
void* debounce_wait_delay(void* arg) {
	int which;

	which = *(int*)arg;
	free(arg);
	
	// fork
	if(sem_wait(&sem_child))
		return 0;
	child_pid = fork();
	if(child_pid < 0) {
		sem_post(&sem_child);
		child_pid = 0;
		return 0;
	}
	else if(child_pid > 0) {
		if(sem_post(&sem_child))
			return 0;
		waitpid(child_pid, 0, 0);
		child_pid = 0;
		return 0;
	}
	else {
		msleep(debounce_wait_time_ms);
		if(sem_wait(&shared->sem_debounce)) {
			exit(1);
		}
		shared->debounce_wait[which] = 0;
		if(sem_post(&shared->sem_debounce)) {
			exit(2);
		}

		// grand cleanup
		sem_destroy(&sem_child);
		munmap(shared, sizeof(struct shared_t));
		close(shmfd);
		gpio_deinit();
		exit(0);
	}

	pthread_exit(0);
}

// Create thread with set timer to clear debounce wait value
int debounce_timer(int which) {
	pthread_t thread;
	pthread_attr_t attr;
	void* arg;
	arg = malloc(sizeof(int));
	if(!arg)
		return -109;
	*(int*)arg = which;

	if(pthread_attr_init(&attr))
		return -97;

	// run new thread
	if(pthread_create(&thread, &attr, debounce_wait_delay, arg))
		return -116;

	if(pthread_attr_destroy(&attr))
		return -100;
	return 0;
}

int program_poll() {
	int i;
	int res = 0;
	bool active[2];
	gpio_edge_t edge;

	while((res = gpio_poll_multiple(sw, sw_count, -1, active)) > 0) {
		if (active[0]) {
			i = 0;
		}
		else if (active[1]) {
			i = 1;
		}
		else {
			printf("Unknown switch.\n");
			break;
		}
		
		if(gpio_read_event(sw[i], &edge, 0))
			return -101;

		if(sem_wait(&sem_child))
			return -119;
		if(child_pid != 0)
			kill(child_pid, SIGUSR1);
		if(sem_post(&sem_child))
			return -112;
		if(sem_wait(&shared->sem_debounce))
			return -119;
		if (!shared->debounce_wait[i]) {
			shared->debounce_wait[i] = 1;
			if(edge == GPIO_EDGE_FALLING) {
				value = (value + (i ? 1 : -1)) % (1<<led_count);
				if ((res = display_value()))
					break;
			}
			if((res = debounce_timer(i)))
				break;
		}
		if(sem_post(&shared->sem_debounce))
			return -112;

		active[0] = active[1] = 0;
	}

	return res;
}

int main(int argc, char** argv) {

	struct sigaction uact = { 0 };
	struct sigaction iact = { 0 };
	
	printf("program version %s\n", VERSION);
#ifndef PERIPHERY_GPIO_CDEV_SUPPORT
	printf("cdev not defined\n");
#endif

	// setup shared memory
	shmfd = shm_open("/program", O_CREAT | O_RDWR, 0644);
	if (shmfd < 0)
		ERR("shm open");
	if(ftruncate(shmfd, sizeof(struct shared_t)))
		ERR("ftruncate");
	shared = mmap(0, sizeof(struct shared_t), PROT_READ | PROT_WRITE, MAP_SHARED, shmfd, 0);
	if(!shared)
		ERR("mmap shared");

	// setup signal handling
	uact.sa_handler = &signal_handler;
	if(sigaction(SIGUSR1, &uact, 0))
		ERR("sigaction sigusr1");

	// init semaphore
	if(sem_init(&shared->sem_debounce, 0, 1) || sem_init(&sem_child, 0, 1))
		ERR("sem init");

	// init gpios
	if(gpio_init())
		ERR("gpio init");
	printf("Initialization complete\n");

	if(program_poll())
		ERR("gpio poll");

	gpio_deinit();
	sem_destroy(&shared->sem_debounce);
	sem_destroy(&sem_child);
	munmap(shared, sizeof(struct shared_t));
	close(shmfd);
	shm_unlink("/program");
	return 0;
}
