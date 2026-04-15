OBJS := gpio_cdev_v1.o gpio_sysfs.o gpio.o program.o
program: $(OBJS)
	$(CC) -o led-display-value-manipulator $(CFLAGS) $(LDFLAGS) $(OBJS)
$(OBJS) : %.o : %.c
	$(CC) -c $(CFLAGS) $< -o $@

