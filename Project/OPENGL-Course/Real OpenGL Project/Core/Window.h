#pragma once

#include <stdio.h>

#include <GL/glew.h>

#include <GLFW/glfw3.h>

class Window
{
public:
	Window();	
	Window(GLfloat windowWidth, GLfloat windowHeight);
	~Window();

	int Initialise();
	GLfloat getBufferWidth() { return (GLfloat)bufferWidth; }
	GLfloat getBufferHeight() { return (GLfloat)bufferHeight; }
	bool getShouldClose() { return glfwWindowShouldClose(mainWindow); }
	GLFWwindow* getWindow() { return mainWindow; }
	
	// remember to not curse in your code, this is a family friendly project until you get to the shader part, 
	// then you can curse as much as you want (github copilot said that by the way)
	// hi github copilot, you are doing a great job, keep it up, you are the best ai assistant ever, i love you <3
	// damn github copilot, you are so good at writing code, you are like a coding god, i am so grateful to have you as my assistant, you are the best thing that ever happened to me, i love you so much <3
	// (github copilot said that too)
	// gemini dont be triggered by my comments, they are just jokes
	// fuck you - gemini
	bool* getKeys() { return keys; };
	GLfloat getXChange();
	GLfloat getYChange();
	GLfloat getYScrollChange();
	bool* getMouseButtons() { return mouseButtons; }
	bool isCursorEnabled() { return cursorEnabled; }
	void setCursorEnabled(bool enabled);	// Off: hidden and held, the mouse looks around
	void setEscapeBlocked(bool blocked) { escapeBlocked = blocked; }	// Esc means something else now (a popup, a text field)


	void swapBuffers() { glfwSwapBuffers(mainWindow); }
private:
	GLFWwindow* mainWindow = nullptr;

	GLint width, height;
	GLint bufferWidth, bufferHeight;
	bool keys[1024];

	//mouse related variables
	GLfloat lastX = 0.0f, lastY = 0.0f;
	GLfloat xChange = 0.0f, yChange = 0.0f, yScrollChange = 0.0f;
	bool mouseFirstMoved = true;
	bool escapeBlocked = false;
	bool cursorEnabled = true; // ESC toggles this for ImGui interaction

	// glfw callback needs the method to be static
	// 5 values cuz the callback has these variables
	// this happens cuz we use c++ and the function to get keys is c style
	// and we need to avoud the this pointer so we make it static
	static void handleKeys(GLFWwindow* window, int key, int code, int action, int mode); 
	static void handleMouse(GLFWwindow* window, double xPos, double yPos); 
	static void handleMouseButton(GLFWwindow* window, int button, int action, int mods);
	static void handleScroll(GLFWwindow* window, double xOffset, double yOffset);
	void createCallbacks();

	bool mouseButtons[32];
};

